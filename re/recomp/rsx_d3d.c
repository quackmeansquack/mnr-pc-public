/* Windows only; Linux: rsx_vk.c (4.3-4.5), the same interface */
#ifdef _WIN32
/* Direct3D 11 backend for the RSX (rsx_gpu.h; the default, MNR_RSX=sw for the software renderer).
 *
 * The front end is shared with the software renderer: rsx.c tracks method state and rsx_render.c
 * collects each draw's element list, then hands it here. What isn't Direct3D (state decode, primitive
 * expansion, vertex layout, pixel conversion, shader cache and compile queue, occlusion reports) is in
 * rsx_gpu_common.c. Programs are translated to HLSL
 * (rsx_hlsl.c) and compiled once; vertex shaders fetch raw big-endian vertex data from a
 * ByteAddressBuffer, so no input layouts are needed.
 *
 * Surfaces: every RSX colour/depth surface (keyed by guest address) is a GPU texture sized in samples
 * (multisampled RSX surfaces are 2x wide / 2x2). A new surface is initialised from guest memory, and
 * reloaded when the CPU writes its pages (write-watch generations). Small surfaces are written back to
 * guest memory at semaphore releases and flips, because the game reads some render results on the CPU
 * (e.g. character composites before the DXT job). Textures whose address is a surface sample that
 * surface directly; others are decoded (raw A,R,G,B) and uploaded once per write generation. */
#define COBJMACROS
#define INITGUID
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include "runtime.h"
#include "host.h"
#include "audio.h"
#include "voice.h"
#include "spu.h"
#include "rsx.h"
#include "rsx_shader.h"
#include "rsx_hlsl.h"
#include "rsx_tex.h"
#include "rsx_gpu.h"
#include "rsx_upscale.h"

uint32_t rsx_fp_addr(void);
#define REG(m) rsx_reg(0, (m))
static inline float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;
static ID3D11DeviceContext1 *ctx1;
static IDXGISwapChain *swap;
static ID3D11RenderTargetView *back_rtv;
static HWND hwnd;
static int failed;

/* ------------------------------------------------------------------ shader compilation */
static double now_s(void) { LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t); return (double)t.QuadPart / f.QuadPart; }
static void *compile_uncached(const char *src, const char *profile, size_t *len);
static long stepdump_force = -1;   /* MNR_D3D_WATCHSTEP: the flip MNR_D3D_STEPDUMP should dump (debug) */
static long long fpdump_want = -2;   /* MNR_D3D_FPDUMP / MNR_D3D_FPDUMP_TEX (debug) */
/* compiled bytecode is cached on disk (MNR\re\shadercache\<hash>.cso), keyed by source and profile */
static void cache_path(const char *src, const char *profile, char path[MAX_PATH]) {
    uint64_t h = rsxc_fnv(profile, strlen(profile), rsxc_fnv(src, strlen(src), RSXC_FNV_BASIS));
    CreateDirectoryA("shadercache", NULL);
    snprintf(path, MAX_PATH, "shadercache\\%016llx.cso", (unsigned long long)h);
}
static void *cache_load(const char *path, size_t *len) {   /* the disk cache's bytecode, or NULL */
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    void *p = n > 0 ? malloc((size_t)n) : NULL;
    if (p && fread(p, 1, (size_t)n, f) == (size_t)n) { fclose(f); *len = (size_t)n; return p; }
    free(p); fclose(f); return NULL;
}
static void *compile_store(const char *src, const char *profile, const char *path, size_t *len) {   /* compile, add to the disk cache */
    void *code = compile_uncached(src, profile, len);
    FILE *f;
    if (code && (f = fopen(path, "wb"))) { fwrite(code, 1, *len, f); fclose(f); }
    return code;
}
static void *compile(const char *src, const char *profile, size_t *len) {
    char path[MAX_PATH]; cache_path(src, profile, path);
    void *code = cache_load(path, len);
    return code ? code : compile_store(src, profile, path, len);
}
static void *compile_uncached(const char *src, const char *profile, size_t *len) {
    double t0 = now_s();
    void *r = NULL;
    InterlockedIncrement((volatile LONG *)&rsx_gpu_compiles); InterlockedIncrement((volatile LONG *)&rsx_gpu_sh_compiles);
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = D3DCompile(src, strlen(src), "rsx", NULL, NULL, "main", profile, D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &code, &err);
    if (FAILED(hr)) {
        static int nfail;
        char name[64]; snprintf(name, sizeof name, "d3d_fail_%d.txt", nfail++);
        FILE *f = fopen(name, "w");
        if (f) { fputs(src, f); if (err) fprintf(f, "\n/*\n%s\n*/\n", (const char *)ID3D10Blob_GetBufferPointer(err)); fclose(f); }
        if (err) ID3D10Blob_Release(err);
        InterlockedAdd((volatile LONG *)&rsx_gpu_sh_compile_us, (LONG)((now_s() - t0) * 1e6));
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    *len = ID3D10Blob_GetBufferSize(code);
    r = malloc(*len); memcpy(r, ID3D10Blob_GetBufferPointer(code), *len);
    ID3D10Blob_Release(code);
    InterlockedAdd((volatile LONG *)&rsx_gpu_sh_compile_us, (LONG)((now_s() - t0) * 1e6));
    return r;
}
static void *state_cache_get(uint64_t k); static void state_cache_put(uint64_t k, void *o);
/* shader slots, keys, background compiles and the shader list: rsx_gpu_common.c (rsxc_sh_*); here the HLSL side */
typedef rsxc_shader_t shader_t;   /* vs / ps: ID3D11VertexShader * / ID3D11PixelShader * */
static char *src_buf;
static const char *sh_prof(int ps) { return ps ? "ps_5_0" : "vs_5_0"; }
static int d3d_vp_source(const uint32_t (*vp)[4], uint32_t start, char *out, size_t cap) { return hlsl_vp(vp, start, out, cap, NULL); }
static int d3d_sh_cached(const char *src, int ps) {   /* in the disk cache */
    char path[MAX_PATH]; cache_path(src, sh_prof(ps), path);
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}
static int d3d_sh_compile(const char *src, int ps) {   /* into the disk cache (the shader list's precompile pass) */
    char path[MAX_PATH]; cache_path(src, sh_prof(ps), path);
    size_t len; void *code = compile_store(src, sh_prof(ps), path, &len);
    if (!code) return 0;
    free(code); return 1;
}
static int d3d_sh_build(shader_t *s, const char *src, int ps) {   /* (worker threads) */
    char path[MAX_PATH]; size_t len = 0; const char *prof = sh_prof(ps);
    cache_path(src, prof, path);
    void *code = cache_load(path, &len);
    if (!code) code = compile_store(src, prof, path, &len);
    int ok = 0;
    if (code) {   /* (the device is free-threaded: creating shaders off the render thread is allowed) */
        if (ps) { ID3D11PixelShader *o = NULL; if (SUCCEEDED(ID3D11Device_CreatePixelShader(dev, code, len, NULL, &o))) { s->ps = o; ok = 1; } }
        else { ID3D11VertexShader *o = NULL; if (SUCCEEDED(ID3D11Device_CreateVertexShader(dev, code, len, NULL, &o))) { s->vs = o; ok = 1; } }
        free(code);
    }
    return ok;
}
static const rsxc_sh_backend_t d3d_sh = {"d3d", d3d_vp_source, hlsl_fp, d3d_sh_cached, d3d_sh_compile, d3d_sh_build};
void rsx_gpu_sh_offline(void) { rsxc_sh_register(&d3d_sh); }

static ID3D11VertexShader *get_vs(void) {
    static uint32_t last_gen = 0xFFFFFFFF, last_start; static ID3D11VertexShader *last_vs;
    uint32_t start = REG(0x1EA0) & 511, end = start;
    if (rsx_vp_gen_pub == last_gen && start == last_start && last_vs) return last_vs;
    last_gen = rsx_vp_gen_pub; last_start = start; last_vs = NULL;
    while (end < 511 && !(rsx_vp[end][3] & 1)) end++;
    uint64_t key = rsxc_vp_key(start, end);
    shader_t *s = rsxc_shader_slot(key);
    if (!s) return NULL;
    if (!rsxc_sh_ready(s)) { last_gen = 0xFFFFFFFF; rsxc_sh_skip = 1; return NULL; }
    if (s->bad) return NULL;
    if (s->vs) return last_vs = s->vs;
    if (getenv("MNR_D3D_TXLLOG")) {   /* debug: vertex programs that fetch vertex textures */
        for (uint32_t i = start; i <= end; i++) { vp_insn_t in; vp_decode(rsx_vp[i], &in);
            if (in.vec_op == 24) { printf("[d3d] VP %u uses TXL unit %u", start, in.tex_num);
                for (int t = 0; t < 4; t++) printf(" | vt%d off %08x fmt %08x ctl %08x rect %08x", t, REG(0x900 + 0x20 * t), REG(0x904 + 0x20 * t), REG(0x90C + 0x20 * t), REG(0x918 + 0x20 * t));
                printf("\n"); break; } }
    }
    if (hlsl_vp((const uint32_t (*)[4])rsx_vp, start, src_buf, 1 << 20, NULL)) {
        s->bad = 1;
        if (getenv("MNR_D3D_FPFAIL")) {   /* debug: disassembly of vertex programs the translator rejects */
            char nm[64]; snprintf(nm, sizeof nm, "vp_fail_%u_%08x.txt", start, (uint32_t)key); FILE *f = fopen(nm, "w");
            if (f) { char b[512]; for (uint32_t i = start; i <= end; i++) { vp_insn_t in; vp_decode(rsx_vp[i], &in); vp_disasm(&in, b, sizeof b); fprintf(f, "%3u: vec %2u sca %2u  %s\n", i, in.vec_op, in.sca_op, b); } fclose(f); }
        }
        return NULL;
    }
    rsxc_sh_list_vp(start, end);   /* the shader list: this program */
    if (rsxc_sh_submit(s, 0, src_buf)) { last_gen = 0xFFFFFFFF; if (!rsxc_sh_ready(s)) { rsxc_sh_skip = 1; return NULL; } return s->bad ? NULL : (last_vs = s->vs); }
    size_t len; void *code = compile(src_buf, "vs_5_0", &len);
    if (!code) { s->bad = 1; return NULL; }
    ID3D11VertexShader *o = NULL;
    if (FAILED(ID3D11Device_CreateVertexShader(dev, code, len, NULL, &o))) s->bad = 1;
    s->vs = o;
    free(code);
    return last_vs = s->vs;
}
static ID3D11PixelShader *get_ps(uint32_t fp_addr, const fp_insn_t *prog, int n, uint32_t ctl, const uint8_t dims[16], int *nconst) {
    shader_t *s = rsxc_shader_slot(rsxc_fp_key(fp_addr, prog, n, ctl, dims));
    if (!s) return NULL;
    if (!rsxc_sh_ready(s)) { rsxc_sh_skip = 1; return NULL; }
    if (s->bad) return NULL;
    if (s->ps) { *nconst = s->nconst; return s->ps; }
    if (hlsl_fp(prog, n, ctl, dims, src_buf, 1 << 20, &s->nconst)) {
        s->bad = 1;
        if (getenv("MNR_D3D_FPFAIL")) {   /* debug: disassembly of fragment programs the translator rejects */
            char nm[64]; snprintf(nm, sizeof nm, "fp_fail_%08x.txt", fp_addr); FILE *f = fopen(nm, "w");
            if (f) { char b[512]; for (int i = 0; i < n; i++) { fp_disasm(&prog[i], b, sizeof b); fprintf(f, "%3d: op %02x else %u end %u rep %u/%u/%u  %s\n", i, prog[i].op, prog[i].else_off, prog[i].end_off, prog[i].rep_init, prog[i].rep_inc, prog[i].rep_count, b); } fclose(f); }
        }
        return NULL;
    }
    {   /* MNR_D3D_FPDUMP=<hex FP register value, as MNR_D3D_SAVETARGET prints it>: disassembly and HLSL of that program (debug) */
        if (fpdump_want == -2) { const char *e = getenv("MNR_D3D_FPDUMP"); fpdump_want = !e ? -1 : !strcmp(e, "all") ? -3 : (long long)strtoull(e, NULL, 16); }   /* "all": every program */
        long long want = fpdump_want;
        if (want == -3 || (want >= 0 && REG(0x08E4) == (uint32_t)want)) {
            char nm[64]; snprintf(nm, sizeof nm, "fp_%08x.txt", REG(0x08E4)); FILE *f = fopen(nm, "w");
            if (f) { char b[512]; for (int i = 0; i < n; i++) { fp_disasm(&prog[i], b, sizeof b); fprintf(f, "%3d: %s\n", i, b); }
                     fprintf(f, "\nctl 0x%08x dims", ctl); for (int i = 0; i < 16; i++) fprintf(f, " %u", dims[i]); fprintf(f, "\n\n%s\n", src_buf); fclose(f); }
        }
    }
    rsxc_sh_list_fp(fp_addr, prog, n, ctl, dims);   /* the shader list: this program and its state */
    if (rsxc_sh_submit(s, 1, src_buf)) { if (!rsxc_sh_ready(s)) { rsxc_sh_skip = 1; return NULL; } *nconst = s->nconst; return s->bad ? NULL : s->ps; }
    size_t len; void *code = compile(src_buf, "ps_5_0", &len);
    if (!code) { s->bad = 1; return NULL; }
    ID3D11PixelShader *o = NULL;
    if (FAILED(ID3D11Device_CreatePixelShader(dev, code, len, NULL, &o))) s->bad = 1;
    s->ps = o;
    free(code);
    *nconst = s->nconst;
    return s->ps;
}

/* ------------------------------------------------------------------ buffers */
static ID3D11Buffer *cb_vpc, *cb_draw, *cb_fpc, *cb_fpd;
static ID3D11Buffer *vbuf, *ebuf; static uint32_t vbuf_size, ebuf_size, ebuf_pos;
static int ds_valid;   /* the draw path's cached pipeline bindings (shaders, buffers, textures) are what the context has */
static ID3D11ShaderResourceView *vbuf_srv;

static ID3D11Buffer *make_cb(uint32_t size) {
    D3D11_BUFFER_DESC d = {(size + 15) & ~15u, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Buffer *b = NULL; ID3D11Device_CreateBuffer(dev, &d, NULL, &b); return b;
}
static void upload(ID3D11Buffer *b, const void *data, size_t n) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, data, n);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)b, 0);
    }
}
/* ring append: NO_OVERWRITE while there is room, DISCARD when wrapping */
static uint32_t ring_put(ID3D11Buffer *b, uint32_t *pos, uint32_t size, const void *data, uint32_t n, uint32_t align) {
    uint32_t off = (*pos + align - 1) / align * align;
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (off + n > size) { off = 0; mode = D3D11_MAP_WRITE_DISCARD; }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)b, 0, mode, 0, &m))) return 0;
    memcpy((uint8_t *)m.pData + off, data, n);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)b, 0);
    *pos = off + n;
    return off;
}
/* ---- vertex bytes (one raw buffer, never discarded). First part: a mirror of the console's video memory, byte for byte,
 * brought up to date a 4 KB page at a time; big tracks draw ~150 MB of vertices a frame, nearly all of it never changing,
 * and a ring that keeps what was drawn before was full, and started again, every six frames. Second part: a ring for data
 * in main memory and data written lately. The card may still be reading a frame or more behind, so both know the frame
 * that used a piece last (vb_frame) and the last one the card has finished (vb_done). */
#define VB_LOCAL (160u << 20)   /* mirrored: the top of video memory, where the game keeps its vertices (416-462 MB; a raw view holds 512 MB in all) */
#define VB_BASE  (0xC0000000u + RSX_LOCAL_BYTES - VB_LOCAL)
#define VB_SEG  (8u << 20)
#define VB_NSEGMAX 64
extern int rsx_vm_on;   /* the mirror in use (MNR_VMIRROR=0, MNR_AB=vmirror) */
static uint32_t vb_mirror, vb_rsize;   /* bytes of the mirror (0: none) and of the ring behind it */
static uint64_t vb_abs, vb_claim;      /* the ring's position and the end of what it may write to, counted on without wrapping */
static uint32_t vb_frame = 1, vb_done, vb_seg_used[VB_NSEGMAX];
static struct { uint32_t gen, used; } *vb_page;   /* per mirrored page: write generation it holds + 1 (0: nothing yet), last frame that drew from it */
static ID3D11Query *vb_q[16], *vb_qnow;
static uint8_t *vb_shadow; static long vb_checked, vb_wrong;   /* MNR_VMVERIFY=1: what the mirror holds, compared with the console's memory at every use */
static void vb_poll(void) {   /* which frames has the card finished? */
    while (vb_done + 1 < vb_frame) {
        uint32_t f = vb_done + 1; BOOL d = 0;
        if (f + 16 >= vb_frame && vb_q[f & 15] && ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)vb_q[f & 15], &d, sizeof d, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE) break;
        vb_done = f;
    }
}
static double vst_wait; static long vst_nwait;   /* MNR_VSTAT: time spent in vb_wait */
static void vb_wait(uint32_t f) {   /* until the card is done with frame f */
    if (f <= vb_done) return;
    vb_poll(); if (f <= vb_done) return;
    int64_t t0 = plat_ticks(); vst_nwait++;
    ID3D11Query **q = &vb_q[f & 15]; BOOL d = 0;
    if (f >= vb_frame) {   /* this very frame: everything sent so far */
        D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0}; q = &vb_qnow;
        if (!*q && FAILED(ID3D11Device_CreateQuery(dev, &qd, q))) { *q = NULL; return; }
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)*q);
    }
    if ((f >= vb_frame || f + 16 >= vb_frame) && *q) while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)*q, &d, sizeof d, 0) == S_FALSE) SwitchToThread();
    if (f < vb_frame) vb_done = f;
    vst_wait += (double)(plat_ticks() - t0) / plat_ticks_freq();
}
static void vb_frame_end(void) {   /* once per present */
    ID3D11Query **q = &vb_q[vb_frame & 15];
    if (vb_frame > 16) vb_wait(vb_frame - 16);
    if (!*q) { D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0}; if (FAILED(ID3D11Device_CreateQuery(dev, &qd, q))) *q = NULL; }
    if (*q) ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)*q);
    vb_frame++; vb_poll();
}
static void vb_use(uint64_t at, uint32_t n) { for (uint64_t a = at / VB_SEG; a <= (at + n - 1) / VB_SEG; a++) vb_seg_used[a % (vb_rsize / VB_SEG)] = vb_frame; }
static uint64_t vb_alloc(uint32_t n) {   /* room for n bytes in the ring: its position (offset in the buffer: vb_off) */
    uint64_t at = (vb_abs + 15) & ~15ull;
    if (at % vb_rsize + n > vb_rsize) at += vb_rsize - at % vb_rsize;
    while (vb_claim < at + n) { uint32_t *u = &vb_seg_used[vb_claim / VB_SEG % (vb_rsize / VB_SEG)]; if (*u) vb_wait(*u); *u = 0; vb_claim += VB_SEG; }
    vb_abs = at + n; return at;
}
/* Runs this close to being overwritten are copied to the front of the ring again rather than drawn from: a piece a draw had
 * used in this frame or the last had to be waited for when the ring came round to it, 1-2 times a frame on big tracks (1-3 ms).
 * MNR_VB_AHEAD=<MB> (0: as before 2026-12-28). */
static uint32_t vb_ahead(void) {
    static int mb = -1; if (mb < 0) { const char *e = getenv("MNR_VB_AHEAD"); mb = e ? atoi(e) : 64; if (mb < 0 || mb > 1024) mb = 64; }
    uint32_t m = (uint32_t)mb << 20; return m < vb_rsize / 4 ? m : vb_rsize / 4;
}
static uint32_t vb_off(uint64_t at) { return vb_mirror + (uint32_t)(at % vb_rsize); }
static double vst_bin[16], vst_busy; static double vst_put, vst_mir, vst_mirput, vst_why[4]; static uint64_t vst_abs;   /* MNR_VSTAT: bytes copied; why: another run or none in the slot, overwritten in the ring, written, written lately */
typedef struct { uint32_t addr, size; uint64_t at, gen, sample; } vc_t;
static vc_t vcache[16384];
static unsigned vc_slot(uint32_t addr, uint32_t size) { return ((addr >> 4) ^ (addr >> 17) ^ size * 2654435761u) & 16383; }
static int make_vbuf(uint32_t n) {
    D3D11_BUFFER_DESC d = {n, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
    D3D11_SHADER_RESOURCE_VIEW_DESC v = {0};
    v.Format = DXGI_FORMAT_R32_TYPELESS; v.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    v.BufferEx.FirstElement = 0; v.BufferEx.NumElements = n / 4; v.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &d, NULL, &vbuf))) { vbuf = NULL; return 0; }
    if (FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)vbuf, &v, &vbuf_srv))) { ID3D11Buffer_Release(vbuf); vbuf = NULL; vbuf_srv = NULL; return 0; }
    vbuf_size = n; return 1;
}
static void ensure_vbuf(uint32_t size) {
    if (vbuf && size <= vb_rsize / 2) return;
    if (vbuf) { ID3D11ShaderResourceView_Release(vbuf_srv); ID3D11Buffer_Release(vbuf); vbuf = NULL; vbuf_srv = NULL; }
    static int want = -1; if (want < 0) { const char *e = getenv("MNR_VMIRROR"); want = !(e && *e == '0'); }
    uint32_t ring = size <= (64u << 20) ? 256u << 20 : (size * 4 + VB_SEG - 1) / VB_SEG * VB_SEG;   /* (a view holds 512 MB at most) */
    if (ring > VB_NSEGMAX * VB_SEG) ring = VB_NSEGMAX * VB_SEG;
    vb_mirror = want && ring <= (512u << 20) - VB_LOCAL ? VB_LOCAL : 0;
    if (vb_mirror && !vb_page) { vb_page = calloc(VB_LOCAL >> 12, sizeof *vb_page); if (!vb_page) vb_mirror = 0; }
    if (vb_mirror && !vb_shadow && getenv("MNR_VMVERIFY")) vb_shadow = malloc(VB_LOCAL);
    if (vb_mirror && !make_vbuf(vb_mirror + ring)) vb_mirror = 0;   /* a card with little memory: the ring alone */
    while (!vbuf && !make_vbuf(ring) && ring / 2 >= size * 2 && ring > (32u << 20)) ring /= 2;
    vb_rsize = ring; vb_abs = vb_claim = 0; memset(vb_seg_used, 0, sizeof vb_seg_used); memset(vcache, 0, sizeof vcache);
    if (vb_page) memset(vb_page, 0, (VB_LOCAL >> 12) * sizeof *vb_page);
    printf("[d3d] vertex buffer: %u MB ring%s\n", ring >> 20, vb_mirror ? ", video memory mirrored" : "");
}
/* the run [addr, addr + size) of video memory from the mirror: its offset; or -1 when it must be copied into the ring (a page
 * to bring up to date is still being read by the card). m: the mapped buffer, mapped here when a page is written. */
static int64_t vb_from_mirror(uint32_t addr, uint32_t size, uint8_t **m) {
    uint32_t o = addr - VB_BASE, p0 = o >> 12, p1 = (o + size - 1) >> 12, stale = 0;
    for (uint32_t p = p0; p <= p1; p++) if (vb_page[p].gen != rsx_page_gen((VB_BASE >> 12) + p) + 1) { stale = 1; if (vb_page[p].used > vb_done) { vst_busy += size; return -1; } }
    if (stale) {
        if (!*m) { D3D11_MAPPED_SUBRESOURCE r; if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)vbuf, 0, D3D11_MAP_WRITE_NO_OVERWRITE, 0, &r))) return -1; *m = r.pData; }
        for (uint32_t p = p0; p <= p1; p++) {
            uint32_t g = rsx_page_gen((VB_BASE >> 12) + p) + 1; if (vb_page[p].gen == g) continue;
            memcpy(*m + ((size_t)p << 12), gp(VB_BASE + (p << 12)), 4096); vb_page[p].gen = g;
            if (vb_shadow) memcpy(vb_shadow + ((size_t)p << 12), gp(VB_BASE + (p << 12)), 4096); vst_mirput += 4096;
        }
    }
    for (uint32_t p = p0; p <= p1; p++) vb_page[p].used = vb_frame;
    if (vb_shadow) {
        vb_checked++;
        if (memcmp(vb_shadow + o, gp(addr), size) && vb_wrong++ < 40) {
            uint32_t i = 0; while (vb_shadow[o + i] == *gp(addr + i)) i++;
            printf("[vmverify] flip %ld: 0x%08x + %u of %u differs (page generation %u)\n", rsx_flips, addr, i, size, rsx_page_gen((addr + i) >> 12));
        }
        if (vb_checked % 200000 == 0) printf("[vmverify] %ld uses checked, %ld differed\n", vb_checked, vb_wrong);
    }
    vst_mir += size; return o;
}
static uint64_t ebuf_lap = 1; static long ixs_hit, ixs_miss, ixs_read;
static void ensure_ebuf(uint32_t count) {
    if (count * 4 <= ebuf_size / 2) return;
    if (ebuf) ID3D11Buffer_Release(ebuf);
    ebuf_size = count * 8 < (32u << 20) ? (32u << 20) : (count * 8 + 0xFFFFF) & ~0xFFFFFu; ebuf_pos = 0; ebuf_lap++;
    D3D11_BUFFER_DESC d = {ebuf_size, D3D11_USAGE_DYNAMIC, D3D11_BIND_INDEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Device_CreateBuffer(dev, &d, NULL, &ebuf);
    ds_valid = 0;   /* (bound with the draw path's other buffers) */
}

/* ------------------------------------------------------------------ surfaces */
typedef struct {
    uint32_t addr, rsx_fmt, depth, w, h, pitch, aa_x, aa_y, swizzled;   /* w, h in samples */
    DXGI_FORMAT dxfmt;
    ID3D11Texture2D *tex;
    ID3D11RenderTargetView *rtv;
    ID3D11DepthStencilView *dsv;
    ID3D11DepthStencilView *dsv_ro;   /* read-only view: lets a draw that writes no depth or stencil sample this buffer */
    ID3D11ShaderResourceView *srv;
    uint64_t guest_gen;   /* guest page generation already reflected in the texture */
    int gpu_dirty;        /* rendered since the last write-back */
    uint32_t dirty_h;     /* rows (samples) drawn since the last write-back: a target re-used at a smaller height must not
                           * write back, or claim, the rows beyond (the ModSpot's paint-job pass draws 288 rows of a 512-row
                           * FP16 target whose memory continues with a 2048x2048 texture) */
    int prot;             /* its guest pages are no-access until something touches them (lazy write-back) */
    rsxc_edges_t edges;   /* its own bytes on the pages it shares with other data */
    int read_back;        /* something read its own bytes in memory (lazy_service_page) */
    int lazy_hits;        /* consecutive syncs after which the CPU touched it: read every frame, write it back eagerly */
    uint64_t last_use;
    uint32_t draw_seq;    /* bumped for every draw into it: the GPU 3D-texture copy (tex3d_srv) reruns only after new drawing */
    uint64_t drawn_at;    /* draw_clock when last rendered to: overlapping surfaces are written back oldest first (wb_sort) */
    long drawn_scan;      /* write-watch scans started by then (rsx_ww_scans): orders CPU writes against the last draw */
    uint64_t dirty_gen;   /* its memory's generation read at its first draw each frame (surf_drawn): CPU writes newer than
                           * that came after the drawing (a statue's paint loaded from the cache into memory a paint job
                           * had just been drawn in showed the other paint, 2026-11-01) */
    long drawn_flip;
    ID3D11Texture2D *fb_tex; ID3D11ShaderResourceView *fb_srv;   /* snapshot for draws that sample their own target (tex_srv) */
    uint32_t pw, ph;      /* the D3D texture's size: w, h, or larger for the main scene at a higher resolution (res_scale) */
} surf_t;
#define NSURF 128
static uint32_t fxaa_addr, scene_addr; static long fxaa_flip, scene_flip; static int fxaa_on(void); static int surf_fxaa(surf_t *s);
static surf_t surfs[NSURF]; static uint32_t surf_epoch = 1;   /* surf_epoch: counts the surfaces made (surf_find) */
/* Which surfaces may be gpu_dirty (a bit is set with the flag, and dropped when a look finds the flag gone): every draw and
 * texture asks, and walking all of surfs for the few there are was 5% of the RSX thread. */
static uint64_t sd_mask[(NSURF + 63) / 64];
#define SURF_SET_DIRTY(s) do { (s)->gpu_dirty = 1; sd_mask[((s) - surfs) >> 6] |= 1ull << (((s) - surfs) & 63); } while (0)
static int surf_dirty_list(surf_t **out) {   /* in slot order */
    int n = 0;
    for (int w = 0; w < (NSURF + 63) / 64; w++) for (uint64_t m = sd_mask[w]; m; m &= m - 1) {
        surf_t *s = &surfs[w * 64 + __builtin_ctzll(m)];
        if (s->tex && s->gpu_dirty) out[n++] = s; else sd_mask[w] &= ~(m & -m);
    }
    return n;
}
static uint64_t use_clock, draw_clock;
/* Surfaces that overlap in memory, written back oldest-drawn first so the newest rendering ends up in guest memory, as
 * on the console. In array order a stale 128x128 avatar target inside a newer 256x256 one was written back last and
 * corrupted the uploaded avatar (2026-10-26). */
static void save_surface_bmp(surf_t *s, const char *name);
static int wb_sort(surf_t **v, int n) {
    for (int i = 1; i < n; i++) { surf_t *x = v[i]; int j = i - 1; while (j >= 0 && v[j]->drawn_at > x->drawn_at) { v[j + 1] = v[j]; j--; } v[j + 1] = x; }
    return n;
}

static DXGI_FORMAT color_dxgi(uint32_t f) {
    switch (rsxc_color_format(f)) {
    case RSXC_FMT_R8: return DXGI_FORMAT_R8_UNORM;
    case RSXC_FMT_RG8: return DXGI_FORMAT_R8G8_UNORM;
    case RSXC_FMT_RGBA16F: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case RSXC_FMT_RGBA32F: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case RSXC_FMT_R32F: return DXGI_FORMAT_R32_FLOAT;
    default: return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}
static uint32_t surf_bytes(const surf_t *s) { return rsxc_surf_bytes(s->depth, s->rsx_fmt, s->w, s->h, s->pitch, s->swizzled); }
static uint32_t surf_dirty_rows(const surf_t *s) {   /* (MNR_D3D_DIRTYROWS, rsx_gpu_common.c) */
    return !rsxc_dirty_rows_on() || s->swizzled || !s->dirty_h || s->dirty_h > s->h ? s->h : s->dirty_h;
}
static uint32_t surf_dirty_bytes(const surf_t *s) { return s->swizzled ? surf_bytes(s) : s->pitch * surf_dirty_rows(s); }
static rsxc_surf_desc_t surf_desc(const surf_t *s) { rsxc_surf_desc_t d = {s->addr, s->rsx_fmt, s->depth, s->w, s->h, s->pitch, s->swizzled}; return d; }

/* guest memory <-> texture contents (the pixel conversion: rsxc_surf_read / rsxc_surf_put) */
static int surf_load_why;
/* rows y0..y1 of the surface from guest memory (the CPU-modified path reloads only the rows it touched) */
static void surf_unprotect(surf_t *s); static uint64_t surf_gen(surf_t *s, uint32_t lo, uint32_t size, int now);
static int surf_upscale_gpu(surf_t *s, uint32_t y0, uint32_t y1, const void *buf, uint32_t bpp);
/* rows y0..y1 of the game-size image in buf into the texture (stretched when the texture is larger: smoothly on the GPU
 * for colour, nearest for depth and anything the GPU path can't take) */
static void surf_update(surf_t *s, uint32_t y0, uint32_t y1, const void *buf, uint32_t bpp) {
    if (s->pw == s->w && s->ph == s->h) {
        D3D11_BOX box = {0, y0, 0, s->w, y1, 1};
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)s->tex, 0, y1 - y0 == s->h ? NULL : &box, buf, s->w * bpp, 0);
        return;
    }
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
    D3D11_BOX box = {0, py0, 0, s->pw, py1, 1};
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)s->tex, 0, &box, o, s->pw * bpp, 0);
    free(o); free(xs);
}
static void surf_load_rows(surf_t *s, uint32_t y0, uint32_t y1) {
    surf_unprotect(s);
    uint32_t rows = y1 - y0, n = s->w * rows, f = s->rsx_fmt;
    rsx_gpu_ld_count[surf_load_why]++; rsx_gpu_ld_pixels += n;
    if (ENVFLAG("MNR_D3D_WBLOG")) { printf("[d3d] flip %ld load(%s) 0x%08x %ux%u fmt %u%s\n", rsx_flips, surf_load_why == 0 ? "new" : surf_load_why == 1 ? "cpu" : "range", s->addr, s->w, s->h, f, s->depth ? " depth" : ""); }
    rsxc_surf_desc_t d = surf_desc(s); uint32_t bpp;
    void *buf = rsxc_surf_read(&d, y0, y1, s->dxfmt == DXGI_FORMAT_R8G8B8A8_UNORM, &bpp);
    surf_update(s, y0, y1, buf, bpp);
    free(buf);
    rsxc_edges_take(&s->edges, s->addr, surf_bytes(s));
}
static void surf_load(surf_t *s) { surf_load_rows(s, 0, s->h); }
/* Lazy write-back. At a semaphore the CPU may read what the GPU rendered, but it almost never does for
 * most small targets (shadow maps, reflections, the minimap), and reading each one back every frame stalls
 * the GPU. Instead their guest pages are made no-access; the first access by any thread faults, and the
 * surface is written back then (by the RSX thread, which owns the D3D context) before the access resumes. */
static uint8_t *prot_page;                 /* per guest page: covered by a protected surface */
static DWORD rsx_tid;                      /* the thread that owns the D3D context */
static volatile uint32_t lazy_flush_addr, lazy_flush_size, lazy_at;   /* or a range to flush (rsx_gpu_flush_range from another thread) */
static HANDLE lazy_done; static CRITICAL_SECTION lazy_cs;
static int wb_last_why; static int wb_why;   /* the cause of the next write-back (rsx_gpu_wb_why, rsx_gpu.h) */
static void surf_writeback(surf_t *s);
static void surf_pages(const surf_t *s, uint32_t *p0, uint32_t *p1) { *p0 = s->addr >> 12; *p1 = (uint32_t)(((uint64_t)s->addr + surf_bytes(s) + 4095) >> 12); }
static void surf_protect(surf_t *s) {
    if (s->prot || !prot_page) return;
    uint32_t p0, p1; surf_pages(s, &p0, &p1);
    for (uint32_t p = p0; p < p1; p++) prot_page[p] = 1;   /* before the pages fault, so the handler knows them */
    s->prot = 1;
    DWORD old; VirtualProtect(gp(p0 << 12), (SIZE_T)(p1 - p0) << 12, PAGE_NOACCESS, &old);
}
static void surf_unprotect(surf_t *s) {
    if (!s->prot) return;
    s->prot = 0;
    uint32_t p0, p1; surf_pages(s, &p0, &p1);
    {   /* protected surfaces sharing these pages: bring them up to date first */
        surf_t *v[NSURF]; int n = 0;
        for (int i = 0; i < NSURF; i++) {
            surf_t *o = &surfs[i]; uint32_t q0, q1;
            if (!o->tex || !o->prot) continue;
            surf_pages(o, &q0, &q1);
            if (q0 < p1 && p0 < q1) v[n++] = o;
        }
        for (int i = 0, k = wb_sort(v, n); i < k; i++) { wb_why = 1; surf_writeback(v[i]); }
    }
    DWORD old; VirtualProtect(gp(p0 << 12), (SIZE_T)(p1 - p0) << 12, PAGE_READWRITE, &old);
    for (uint32_t p = p0; p < p1; p++) prot_page[p] = 0;
}
/* at: the address touched, or 0. When it belongs to none of the surfaces on the page, only that page is opened: the
 * surfaces stay as they are, on the GPU. (A 256x256 colour and depth pair of every race ends inside a page that also holds
 * a texture: each read of the texture wrote both back - a wait for the GPU every frame - which made the texture look
 * rewritten, so it was read again the next frame.) Not for a surface something does read in memory (nor one in main memory,
 * where the CPU and SPU jobs do read pictures: thumbnails): its first and last
 * bytes would be read as they were. */
static void lazy_service_page(uint32_t page, uint32_t at) {
    surf_t *v[NSURF]; int n = 0, inside = 0;
    for (int i = 0; i < NSURF; i++) {
        surf_t *o = &surfs[i]; uint32_t q0, q1;
        if (!o->tex || !o->prot) continue;
        surf_pages(o, &q0, &q1);
        if (q0 > page || page >= q1) continue;
        v[n++] = o;
        if (at >= o->addr && at < o->addr + surf_bytes(o)) o->read_back = 1;
        if (!at || o->read_back || o->addr < 0xC0000000u) inside = 1;
    }
    if (inside || !n) for (int i = 0, k = wb_sort(v, n); i < k; i++) { v[i]->lazy_hits++; wb_why = 2; surf_writeback(v[i]); }
    if (prot_page[page]) { DWORD old; VirtualProtect(gp(page << 12), 4096, PAGE_READWRITE, &old); prot_page[page] = 0; }
}
void rsx_gpu_flush_range(uint32_t addr, uint32_t size);
void rsx_gpu_lazy_service(void) {   /* on the RSX thread, between commands and while it waits */
    long r = rsx_gpu_lazy_req;
    if (!r) return;
    if (r > 0) lazy_service_page((uint32_t)(r - 1), lazy_at);
    else rsx_gpu_flush_range(lazy_flush_addr, lazy_flush_size);
    rsx_gpu_lazy_req = 0;
    SetEvent(lazy_done);
}
static void lazy_request(long r, uint32_t at) {   /* from another thread: have the RSX thread do it and wait */
    EnterCriticalSection(&lazy_cs);
    lazy_at = at;
    ResetEvent(lazy_done);
    rsx_gpu_lazy_req = r; rsx_cp_wake();
    if (WaitForSingleObject(lazy_done, 3000) != WAIT_OBJECT_0) {
        static int warned; if (!warned++) fprintf(stderr, "[d3d] lazy write-back request timed out\n");
        if (r > 0 && prot_page[r - 1]) { DWORD old; VirtualProtect(gp((uint32_t)(r - 1) << 12), 4096, PAGE_READWRITE, &old); prot_page[r - 1] = 0; }
        rsx_gpu_lazy_req = 0;
    }
    LeaveCriticalSection(&lazy_cs);
}
static LONG CALLBACK lazy_fault(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e->ExceptionRecord->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *a = (uint8_t *)e->ExceptionRecord->ExceptionInformation[1];
    if (a < guest_mem || a >= guest_mem + 0x100000000ull) return EXCEPTION_CONTINUE_SEARCH;
    uint32_t page = (uint32_t)((a - guest_mem) >> 12);
    if (!prot_page[page]) {   /* unprotected meanwhile (the flag is cleared after the pages) */
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery(a, &mi, sizeof mi) && (mi.Protect & (PAGE_READWRITE | PAGE_READONLY))) return EXCEPTION_CONTINUE_EXECUTION;
        return EXCEPTION_CONTINUE_SEARCH;
    }
    {   static int lg = -1; static volatile long n; if (lg < 0) lg = getenv("MNR_LAZY_LOG") != NULL;   /* debug: who reads written-back surfaces */
        if (lg && InterlockedIncrement(&n) <= 60) {
            printf("[lazy] flip %ld page 0x%08x read by thread %lu at rip %p%s\n", rsx_flips, page << 12, GetCurrentThreadId(), (void *)(e->ContextRecord->Rip - (DWORD64)GetModuleHandleA(NULL) + 0x140000000ull), GetCurrentThreadId() == rsx_tid ? " (RSX thread)" : ""); } }
    if (GetCurrentThreadId() == rsx_tid) lazy_service_page(page, (uint32_t)(a - guest_mem));   /* the RSX thread itself (our own code reading guest memory) */
    else lazy_request((long)page + 1, (uint32_t)(a - guest_mem));
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void lazy_open(uint32_t page) { if (prot_page && prot_page[page]) { DWORD old; VirtualProtect(gp(page << 12), 4096, PAGE_READWRITE, &old); prot_page[page] = 0; } }
static uint64_t surf_gen(surf_t *s, uint32_t lo, uint32_t size, int now) { return rsxc_edges_gen(&s->edges, lo, size, now, lazy_open); }   /* writes to the surface's own bytes */
static void lazy_init(void) {
    prot_page = calloc(1u << 20, 1);
    rsx_tid = GetCurrentThreadId();
    lazy_done = CreateEventA(NULL, TRUE, FALSE, NULL);
    InitializeCriticalSection(&lazy_cs);
    AddVectoredExceptionHandler(1, lazy_fault);
}
static int lazy_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("MNR_D3D_LAZY"); on = !(e && *e == '0'); } return on; }

static void surf_writeback_body(surf_t *s);
/* Memory the CPU (or a newer write-back) rewrote after this surface's last draw is newer than the surface, and is left alone
 * when the surface is written to memory (rsxc_surf_put).
 * A stale 1280x720 target written back over a podium kart's paint, normal and shine maps, just read from the
 * composite cache, made the kart grainy (2026-10-31). */
static void surf_writeback(surf_t *s) {
    int why = wb_why; wb_why = 0; wb_last_why = why;
    surf_unprotect(s);   /* we are about to write its pages (and the CPU will read them) */
    if (!s->gpu_dirty) return;
    rsx_gpu_wb_count++; rsx_gpu_wb_pixels += (uint64_t)s->w * s->h;
    rsx_gpu_wb_why[why]++; rsx_gpu_wb_why_px[why] += (uint64_t)s->w * s->h;
    if (why == 6) { rsx_gpu_last_flush[0] = s->addr; rsx_gpu_last_flush[1] = s->w; rsx_gpu_last_flush[2] = s->h; rsx_gpu_last_flush[3] = s->rsx_fmt; rsx_gpu_last_flush[4] = rsx_gpu_flush_from; }
    double t0 = now_s();
    /* Newer surfaces over the bytes about to be written: see below. */
    surf_t *v[NSURF]; int n = 0;
    uint32_t a0 = s->addr, a1 = s->addr + surf_bytes(s);
    for (int i = 0; i < NSURF; i++) {
        surf_t *o = &surfs[i];
        if (o == s || !o->tex || o->depth != s->depth || o->drawn_at <= s->drawn_at) continue;
        if (o->addr < a1 && a0 < o->addr + surf_bytes(o)) v[n++] = o;
    }
    wb_sort(v, n);
    for (int i = 0; i < n; i++) { surf_unprotect(v[i]); }
    surf_writeback_body(s);
    {   /* Newer surfaces over the bytes just written: their pictures were overwritten with older ones, so write them
         * again, oldest first, and memory holds the latest rendering, as on the console. The avatar's kart shot is
         * drawn at a 512x512 target 192 rows into an older one; the older one written back later put its rows over
         * it, the downscale then read memory, and the uploaded avatar came out cut (2026-10-26). */
        for (int i = 0; i < n; i++) {
            surf_t *o = v[i];
            if (!o->gpu_dirty) {   /* only down to the rows the older write-back reached */
                uint32_t rows = o->swizzled || !o->pitch ? o->h : (a1 - o->addr + o->pitch - 1) / o->pitch;
                SURF_SET_DIRTY(o); o->dirty_h = rows < o->h ? rows : o->h;
            }
            surf_unprotect(o);
            surf_writeback_body(o);
        }
    }
    rsx_gpu_wb_s += now_s() - t0;
}
static void surf_writeback_body(surf_t *s) {
    uint32_t rows = surf_dirty_rows(s);
    /* Rows below those drawn since the last sync that the game has written meanwhile: its data is newer than ours, so
     * they are not written back. The UFG creation thumbnails (DXT, compressed into memory overlapping the bottom of a
     * 1280x720 target the menus only draw the top of) were overwritten with our pixels and showed as noise. */
    if (!s->swizzled && s->dirty_h && s->dirty_h < s->h && rows > s->dirty_h &&
        surf_gen(s, s->addr + s->pitch * s->dirty_h, s->pitch * (s->h - s->dirty_h), 1) > s->guest_gen) rows = s->dirty_h;
    {   static int tl = -1; static int n; if (tl < 0) tl = getenv("MNR_THUMB_LOG") != NULL;   /* debug: GPU results written back to memory */
        if (tl && n++ < 3000) printf("[thumb] writeback 0x%08x %ux%u fmt %u pitch %u rows %u why %d from %u flip %ld\n", s->addr, s->w, s->h, s->rsx_fmt, s->pitch, rows, wb_last_why, rsx_gpu_flush_from, rsx_flips); }
    uint64_t thr = s->dirty_gen > s->guest_gen ? s->dirty_gen : s->guest_gen; rsxc_put_t put = {0};
    s->gpu_dirty = 0; s->dirty_h = 0;
    /* surfaces sharing a 4 KB page with this one (but not its bytes) would see our write as a CPU
     * modification and reload: remember which were current so they stay current */
    uint32_t a0 = s->addr, a1 = s->addr + (s->swizzled ? surf_bytes(s) : s->pitch * rows), pg0 = a0 & ~4095u, pg1 = (a1 + 4095) & ~4095u;
    surf_t *keep[NSURF]; int nkeep = 0;
    for (int i = 0; i < NSURF; i++) {
        surf_t *o = &surfs[i];
        if (o == s || !o->tex) continue;
        uint32_t b0 = o->addr, b1 = o->addr + surf_bytes(o);
        if (b0 < pg1 && pg0 < b1 && !(b0 < a1 && a0 < b1) && surf_gen(o, b0, b1 - b0, 1) <= o->guest_gen) keep[nkeep++] = o;
    }
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(s->tex, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) return;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)s->tex);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        rsxc_surf_desc_t sd = surf_desc(s);   /* (resampled to the game's size when the texture is larger) */
        { static int wait = -1; if (wait < 0) { const char *e = getenv("MNR_WB_DELAY"); wait = e ? atoi(e) : 0; } if (wait && s->w * s->h > 512 * 512 && s->w != 1280) Sleep((DWORD)wait); }   /* (tests: a slow graphics card, for the big targets a race leaves behind) */
        rsxc_surf_put(&sd, rows, m.pData, m.RowPitch, s->pw, s->ph, s->dxfmt == DXGI_FORMAT_R8G8B8A8_UNORM, thr, s->drawn_at, &s->edges, &put);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    }
    ID3D11Texture2D_Release(st);
    s->guest_gen = rsx_range_gen_now(s->addr, surf_bytes(s));   /* our own writes are not CPU modifications */
    rsxc_edges_take(&s->edges, s->addr, surf_bytes(s));
    for (int i = 0; i < nkeep; i++) keep[i]->guest_gen = rsx_range_gen_now(keep[i]->addr, surf_bytes(keep[i]));
    uint32_t kept = rsxc_surf_put_done(&put, &s->edges);
    static int nl; if (kept && nl++ < 40) printf("[d3d] surface 0x%08x %ux%u written back, %u pages the game wrote after its last draw left alone\n", s->addr, s->w, s->h, kept);
}
/* the bound render targets, viewport and scissor, so unchanged ones aren't re-sent to the driver on every draw */
static ID3D11RenderTargetView *bound_rtv[4]; static ID3D11DepthStencilView *bound_dsv; static int bound_valid;
static D3D11_VIEWPORT bound_vp; static D3D11_RECT bound_sc;
static void dstate_invalidate(void) { ds_valid = 0; }
static void targets_invalidate(void) { bound_valid = 0; ds_valid = 0; }
static void surf_free(surf_t *s) {
    targets_invalidate();
    if (s->rtv) ID3D11RenderTargetView_Release(s->rtv);
    if (s->dsv) ID3D11DepthStencilView_Release(s->dsv);
    if (s->dsv_ro) ID3D11DepthStencilView_Release(s->dsv_ro);
    if (s->srv) ID3D11ShaderResourceView_Release(s->srv);
    if (s->tex) ID3D11Texture2D_Release(s->tex);
    if (s->fb_srv) ID3D11ShaderResourceView_Release(s->fb_srv);
    if (s->fb_tex) ID3D11Texture2D_Release(s->fb_tex);
    free(s->edges.b);
    memset(s, 0, sizeof *s);
}
static surf_t *surf_find(uint32_t addr, int depth) {   /* (looked up for every texture of every draw: remember the last hit per address) */
    static uint8_t last[512];
    unsigned h = ((addr >> 8) ^ (addr >> 17) ^ (unsigned)depth) & 511;
    surf_t *c = &surfs[last[h]];
    if (c->tex && c->addr == addr && c->depth == (uint32_t)depth) return c;
    /* most textures are no surface at all, and said so by comparing all of them, twice per texture of every draw:
     * remember that until a surface is made */
    static struct { uint32_t addr, epoch; } none[2][1024];
    unsigned k = ((addr >> 7) ^ (addr >> 17)) & 1023;
    if (none[depth != 0][k].epoch == surf_epoch && none[depth != 0][k].addr == addr) return NULL;
    for (int i = 0; i < NSURF; i++) if (surfs[i].tex && surfs[i].addr == addr && surfs[i].depth == (uint32_t)depth) { last[h] = (uint8_t)i; return &surfs[i]; }
    none[depth != 0][k].addr = addr; none[depth != 0][k].epoch = surf_epoch;
    return NULL;
}
static surf_t *surf_get(uint32_t addr, int depth, uint32_t rsx_fmt, uint32_t w, uint32_t h, uint32_t pitch, uint32_t aax, uint32_t aay, int swizzled) {
    surf_t *s = surf_find(addr, depth);
    if (s && (s->rsx_fmt != rsx_fmt || s->w < w || s->h < h || s->pitch != pitch || s->swizzled != swizzled)) {
        wb_why = 3; surf_writeback(s); surf_free(s); s = NULL;
    }
    if (!s) {
        surf_t *victim = &surfs[0];
        for (int i = 0; i < NSURF; i++) { if (!surfs[i].tex) { victim = &surfs[i]; break; } if (surfs[i].last_use < victim->last_use) victim = &surfs[i]; }
        if (victim->tex) { wb_why = 4; surf_writeback(victim); surf_free(victim); }
        s = victim;
        surf_epoch++;
        s->addr = addr; s->depth = depth; s->rsx_fmt = rsx_fmt; s->w = w; s->h = h; s->pitch = pitch; s->aa_x = aax; s->aa_y = aay; s->swizzled = swizzled;
        rsxc_target_size(w, h, swizzled, &s->pw, &s->ph);   /* larger or smaller for the main scene (MNR_RESOLUTION, MNR_GAME_AA) */
        D3D11_TEXTURE2D_DESC d = {s->pw, s->ph, 1, 1, 0, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (depth) {
            d.Format = rsx_fmt == 1 ? DXGI_FORMAT_R16_TYPELESS : DXGI_FORMAT_R24G8_TYPELESS;
            d.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
        } else {
            d.Format = color_dxgi(rsx_fmt);
            d.BindFlags |= D3D11_BIND_RENDER_TARGET;
        }
        s->dxfmt = d.Format;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &s->tex))) { memset(s, 0, sizeof *s); return NULL; }
        if (depth) {
            D3D11_DEPTH_STENCIL_VIEW_DESC dv = {rsx_fmt == 1 ? DXGI_FORMAT_D16_UNORM : DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_DSV_DIMENSION_TEXTURE2D, 0};
            ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)s->tex, &dv, &s->dsv);
            dv.Flags = D3D11_DSV_READ_ONLY_DEPTH | (rsx_fmt == 1 ? 0 : D3D11_DSV_READ_ONLY_STENCIL);
            if (FAILED(ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)s->tex, &dv, &s->dsv_ro))) s->dsv_ro = NULL;
            D3D11_SHADER_RESOURCE_VIEW_DESC sv = {0};
            sv.Format = rsx_fmt == 1 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
            ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)s->tex, &sv, &s->srv);
        } else {
            ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)s->tex, NULL, &s->rtv);
            ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)s->tex, NULL, &s->srv);
        }
        surf_load_why = 0; surf_load(s);
        s->guest_gen = rsx_range_gen_now(addr, surf_bytes(s));
    } else {
        uint64_t g = surf_gen(s, addr, surf_bytes(s), 0);
        if (g > s->guest_gen) {   /* the CPU (or a copy) wrote this memory: take its contents */
            if (s->gpu_dirty && ENVFLAG("MNR_D3D_LOG")) printf("[d3d] surface 0x%08x overwritten by the CPU while GPU-dirty\n", addr);
            if (ENVFLAG("MNR_D3D_WBLOG")) { void rsx_range_report(uint32_t, uint32_t, uint64_t); rsx_range_report(addr, surf_bytes(s), s->guest_gen); }
            uint32_t lo, hi, bytes = surf_bytes(s);
            surf_load_why = 1;
            if (!s->swizzled && rsx_range_dirty_span(addr, bytes, s->guest_gen, &lo, &hi) && hi - lo < bytes / 4) {
                uint32_t y0 = (lo > addr ? lo - addr : 0) / s->pitch, y1 = (hi - addr + s->pitch - 1) / s->pitch;
                if (y1 > s->h) y1 = s->h;
                if (y0 < y1) surf_load_rows(s, y0, y1);
            } else surf_load(s);
            s->guest_gen = g; s->gpu_dirty = 0; s->dirty_h = 0;
        }
    }
    s->last_use = ++use_clock;
    return s;
}

/* write back surfaces the CPU may read: everything but big targets (the display and the main 3D
 * buffers are only read by the GPU here) */
void rsx_gpu_sync(void) {
    if (!dev) return;
    static long long max_px = -1;
    if (max_px < 0) { const char *e = getenv("MNR_D3D_SYNC_MAX"); max_px = e ? atoll(e) : 512 * 512; }
    { static long off = -2; if (off == -2) { const char *e = getenv("MNR_D3D_SYNC_OFF_AT"); off = e ? atol(e) : -1; }   /* experiment: no writebacks from <flip> on */
      if (off >= 0 && rsx_flips >= off) return; }
    for (int i = 0; i < NSURF; i++) {
        surf_t *s = &surfs[i];
        if (s->tex && s->gpu_dirty && (long long)s->w * s->h <= max_px) {
            /* lazily, unless the CPU has read it after each of the last few syncs (then the fault and the
             * round trip to this thread cost the reader more than an eager write-back costs here); every
             * 256 flips such surfaces are tried lazily again */
            if (lazy_on() && (s->lazy_hits < 3 || (rsx_flips & 255) == 0)) { if (s->lazy_hits >= 3) s->lazy_hits = 0; surf_protect(s); continue; }
            if (ENVFLAG("MNR_D3D_WBLOG")) printf("[d3d] writeback 0x%08x %ux%u fmt %u%s\n", s->addr, s->w, s->h, s->rsx_fmt, s->depth ? " depth" : "");
            wb_why = 5; surf_writeback(s);
        }
    }
}
static int flush_range_count(uint32_t addr, uint32_t size);
void rsx_gpu_flush_range(uint32_t addr, uint32_t size) {   /* before the RSX copies from guest memory */
    if (!dev) return;
    if (rsx_tid && GetCurrentThreadId() != rsx_tid) {   /* another thread (e.g. an SPU job hook): the RSX thread owns the context */
        EnterCriticalSection(&lazy_cs);   /* (re-entrant: lazy_request takes it again) */
        lazy_flush_addr = addr; lazy_flush_size = size; lazy_request(-1, 0);
        LeaveCriticalSection(&lazy_cs);
        return;
    }
    flush_range_count(addr, size);
}
static int flush_range_count(uint32_t addr, uint32_t size) {   /* (on the RSX thread) write back GPU surfaces over the range; how many */
    surf_t *v[NSURF]; int n = 0;
    if (rsx_gpu_flush_from == 5 && getenv("MNR_IMGENC_DUMP")) {   /* debug: every surface over an encoder's source, as the GPU has it */
        static int k;
        for (int i = 0; i < NSURF; i++) {
            surf_t *s = &surfs[i];
            if (!s->tex || s->depth || !(s->addr < addr + size && addr < s->addr + surf_bytes(s))) continue;
            char nm[96]; snprintf(nm, sizeof nm, "enc_%02d_surf_%08x_%ux%u.bmp", k, s->addr, s->w, s->h);
            printf("[encdump] %d: surface 0x%08x %ux%u fmt %u pitch %u dirty %d rows %u drawn_at %llu prot %d\n", k, s->addr, s->w, s->h, s->rsx_fmt, s->pitch, s->gpu_dirty, s->dirty_h, (unsigned long long)s->drawn_at, s->prot);
            save_surface_bmp(s, nm);
        }
        k++;
    }
    for (int i = 0; i < NSURF; i++) {
        surf_t *s = &surfs[i];
        if (s->tex && s->gpu_dirty && addr < s->addr + surf_dirty_bytes(s) && s->addr < addr + size) v[n++] = s;
    }
    for (int i = 0, k = wb_sort(v, n); i < k; i++) { wb_why = 6; surf_writeback(v[i]); }
    return n;
}

/* ------------------------------------------------------------------ textures */
typedef struct {
    uint32_t addr, fmt, w, h, pitch, linear, isf, levels;
    uint64_t gen, last_use;
    ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv;
    uint64_t hash;   /* debug (MNR_TEX_RELOAD): FNV of the guest bytes when last loaded */
    long sample_flip;   /* the frame the safety net last sampled it in */
} dtex_t;
#define NDTEX 4096
static dtex_t dtex[NDTEX];
/* 3D textures (e.g. the colour-grading LUT the game renders into a 32x1024 surface and samples as
 * 32x32x32): write back any GPU surface over that memory, decode the slices and upload a Texture3D */
static struct { uint32_t addr, w, h, d; uint64_t gen; ID3D11Texture3D *tex; ID3D11ShaderResourceView *srv; uint32_t seq; int from_gpu, uav_ok; } t3[16];
/* The colour-grading table is drawn on the GPU every frame into a 32x1024 target and sampled as a 32x32x32 3D texture.
 * Instead of writing it back to guest memory and re-uploading it (a GPU stall, ~5 ms a frame), a compute shader copies
 * it into the 3D texture: texel (x, y, z) = target (x, z * h + y), channels as the CPU decode produces them (A, R, G, B
 * bytes in R, G, B, A; A8R8G8B8 targets keep alpha in .a). MNR_D3D_LUT_CPU=1 turns it off. */
static ID3D11ComputeShader *lut_cs; static ID3D11Buffer *lut_cb;
static const char *lut_cs_src =
    "Texture2D<float4> src : register(t0);\n"
    "RWTexture3D<unorm float4> dst : register(u0);\n"
    "cbuffer c : register(b0) { uint w, h, d, opaque; }\n"
    "[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
    "    if (id.x >= w || id.y >= h || id.z >= d) return;\n"
    "    float4 p = src.Load(int3(id.x, id.z * h + id.y, 0));\n"
    "    dst[id] = float4(opaque ? 1.0 : p.a, p.r, p.g, p.b);\n"
    "}\n";
static int lut_gpu_copy(ID3D11Texture3D *dst3, const rsx_texinfo_t *ti, surf_t *o) {
    if (!lut_cs) {
        size_t len; void *code = compile(lut_cs_src, "cs_5_0", &len);
        if (!code || FAILED(ID3D11Device_CreateComputeShader(dev, code, len, NULL, &lut_cs))) { free(code); return 0; }
        free(code);
        D3D11_BUFFER_DESC bd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        ID3D11Device_CreateBuffer(dev, &bd, NULL, &lut_cb);
    }
    ID3D11UnorderedAccessView *uav = NULL;
    if (FAILED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)dst3, NULL, &uav))) return 0;
    uint32_t cb[4] = {ti->w, ti->h, ti->depth, o->rsx_fmt == 4 || o->rsx_fmt == 5};
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)lut_cb, 0, NULL, cb, 0, 0);
    ID3D11RenderTargetView *none_rtv[4] = {0};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 4, none_rtv, NULL);   /* the target can't be read while bound for output */
    ID3D11DeviceContext_CSSetShader(ctx, lut_cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 1, &o->srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &uav, NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(ctx, 0, 1, &lut_cb);
    ID3D11DeviceContext_Dispatch(ctx, (ti->w + 7) / 8, (ti->h + 7) / 8, ti->depth);
    ID3D11ShaderResourceView *no_srv = NULL; ID3D11UnorderedAccessView *no_uav = NULL;
    ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 1, &no_srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &no_uav, NULL);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 4, bound_rtv, bound_dsv);   /* back to the draw's targets */
    dstate_invalidate();   /* (binding targets unbinds any of them still bound as textures) */
    ID3D11UnorderedAccessView_Release(uav);
    return 1;
}
static ID3D11ShaderResourceView *tex3d_srv(int u, const rsx_texinfo_t *ti) {
    {   /* GPU path: the table is a plain 32-bit colour target exactly covering the texture, not bound for this draw */
        static int cpu = -1; if (cpu < 0) cpu = getenv("MNR_D3D_LUT_CPU") != NULL;
        surf_t *o = cpu ? NULL : surf_find(ti->addr, 0);
        int bound = 0;
        if (o) for (int i = 0; i < 4; i++) if (bound_rtv[i] && bound_rtv[i] == o->rtv) bound = 1;
        if (o && o->gpu_dirty && !bound && !o->swizzled && o->aa_x == 1 && o->aa_y == 1 && o->dxfmt == DXGI_FORMAT_R8G8B8A8_UNORM &&
            (o->rsx_fmt == 8 || o->rsx_fmt == 4 || o->rsx_fmt == 5) && (ti->fmt == 0x85 || ti->fmt == 0x9E) &&
            o->w == ti->w && o->h >= ti->h * ti->depth && o->pitch == ti->w * 4) {
            int slot = -1;
            for (int i = 0; i < 16; i++) if (t3[i].tex && t3[i].addr == ti->addr && t3[i].w == ti->w && t3[i].h == ti->h && t3[i].d == ti->depth && t3[i].uav_ok) { slot = i; break; }
            if (slot >= 0 && t3[slot].seq == o->draw_seq && t3[slot].from_gpu) return t3[slot].srv;   /* not drawn since the copy */
            if (slot < 0) {
                for (int i = 0; i < 16; i++) if (t3[i].tex && t3[i].addr == ti->addr) { ID3D11ShaderResourceView_Release(t3[i].srv); ID3D11Texture3D_Release(t3[i].tex); t3[i].tex = NULL; }
                for (int i = 0; i < 16; i++) if (!t3[i].tex) { slot = i; break; }
                if (slot < 0) { slot = 0; ID3D11ShaderResourceView_Release(t3[0].srv); ID3D11Texture3D_Release(t3[0].tex); t3[0].tex = NULL; }
                D3D11_TEXTURE3D_DESC d = {ti->w, ti->h, ti->depth, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0};
                if (FAILED(ID3D11Device_CreateTexture3D(dev, &d, NULL, &t3[slot].tex))) { t3[slot].tex = NULL; goto cpu_path; }
                ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)t3[slot].tex, NULL, &t3[slot].srv);
                t3[slot].addr = ti->addr; t3[slot].w = ti->w; t3[slot].h = ti->h; t3[slot].d = ti->depth; t3[slot].uav_ok = 1;
            }
            if (lut_gpu_copy(t3[slot].tex, ti, o)) {
                t3[slot].seq = o->draw_seq; t3[slot].from_gpu = 1; t3[slot].gen = 0;   /* a later CPU write makes the CPU path take over */
                return t3[slot].srv;
            }
        }
    }
cpu_path:;
    /* sampled by nearly every draw: the exact (system call) check only after a write-back of ours, else the
     * once-per-frame one (an uncached check per draw was a quarter of the RSX thread's time) */
    uint64_t g = flush_range_count(ti->addr, ti->bytes) ? rsx_range_gen_now(ti->addr, ti->bytes) : rsx_range_gen(ti->addr, ti->bytes);
    int slot = -1;
    for (int i = 0; i < 16; i++) if (t3[i].tex && t3[i].addr == ti->addr && t3[i].w == ti->w && t3[i].h == ti->h && t3[i].d == ti->depth) { slot = i; break; }
    if (slot >= 0 && t3[slot].gen >= g && !t3[slot].from_gpu) return t3[slot].srv;
    if (slot < 0) {
        for (int i = 0; i < 16; i++) if (!t3[i].tex) { slot = i; break; }
        if (slot < 0) { slot = 0; ID3D11ShaderResourceView_Release(t3[0].srv); ID3D11Texture3D_Release(t3[0].tex); t3[0].tex = NULL; }
        D3D11_TEXTURE3D_DESC d = {ti->w, ti->h, ti->depth, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0};
        if (FAILED(ID3D11Device_CreateTexture3D(dev, &d, NULL, &t3[slot].tex))) { t3[slot].tex = NULL; return NULL; }
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)t3[slot].tex, NULL, &t3[slot].srv);
        t3[slot].addr = ti->addr; t3[slot].w = ti->w; t3[slot].h = ti->h; t3[slot].d = ti->depth;
    }
    uint8_t *buf = malloc((size_t)ti->w * ti->h * ti->depth * 4);
    rsx_tex_decode_3d(u, ti->depth, buf);
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)t3[slot].tex, 0, NULL, buf, ti->w * 4, ti->w * ti->h * 4);
    free(buf);
    t3[slot].gen = g; t3[slot].from_gpu = 0; t3[slot].uav_ok = 1;
    return t3[slot].srv;
}
/* cube maps (sky, environment lighting): six faces after each other, each face's mip chain padded to 128 bytes */
void rsx_tex_decode_level_off(int u, uint32_t level, uint32_t off, void *dst);
static struct { uint32_t addr, w, fmt, levels; uint64_t gen; ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv; } tcube[32];
static ID3D11ShaderResourceView *cube_srv(int u, const rsx_texinfo_t *ti) {
    uint32_t face = (ti->bytes + 127) & ~127u, levels = ti->levels ? ti->levels : 1;
    rsx_gpu_flush_range(ti->addr, face * 6);
    uint64_t g = rsx_range_gen(ti->addr, face * 6);
    int slot = -1;
    for (int i = 0; i < 32; i++) if (tcube[i].tex && tcube[i].addr == ti->addr && tcube[i].w == ti->w && tcube[i].fmt == ti->fmt && tcube[i].levels == levels) { slot = i; break; }
    if (slot >= 0 && tcube[slot].gen >= g) return tcube[slot].srv;
    if (slot < 0) {
        for (int i = 0; i < 32; i++) if (!tcube[i].tex) { slot = i; break; }
        if (slot < 0) { slot = (int)(g % 32); ID3D11ShaderResourceView_Release(tcube[slot].srv); ID3D11Texture2D_Release(tcube[slot].tex); tcube[slot].tex = NULL; }
        D3D11_TEXTURE2D_DESC d = {ti->w, ti->w, levels, 6, ti->is_float ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                  D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TEXTURECUBE};
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &tcube[slot].tex))) { tcube[slot].tex = NULL; return NULL; }
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {0};
        sv.Format = d.Format; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE; sv.TextureCube.MipLevels = levels;
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tcube[slot].tex, &sv, &tcube[slot].srv);
        tcube[slot].addr = ti->addr; tcube[slot].w = ti->w; tcube[slot].fmt = ti->fmt; tcube[slot].levels = levels;
    }
    size_t px = ti->is_float ? 16 : 4;
    void *buf = malloc((size_t)ti->w * ti->w * px);
    for (uint32_t f = 0; f < 6; f++)
        for (uint32_t l = 0; l < levels; l++) {
            uint32_t lw = ti->w >> l ? ti->w >> l : 1;
            rsx_tex_decode_level_off(u, l, f * face, buf);
            ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)tcube[slot].tex, f * levels + l, NULL, buf, lw * (UINT)px, 0);
        }
    free(buf);
    tcube[slot].gen = g; rsx_gpu_uploads++;
    return tcube[slot].srv;
}
/* debug: MNR_TEX_LOG=1 - what the renderer does with each 128x128 texture (thumbnails), once a second per texture */
static void texlog(const rsx_texinfo_t *ti, const char *what, uint64_t g, uint64_t have) {
    static int tl = -1; if (tl < 0) tl = getenv("MNR_TEX_LOG") != NULL;
    if (!tl || ti->w != 128 || ti->h != 128) return;
    static struct { uint32_t addr; const char *what; ULONGLONG t; } seen[512]; static volatile long n;
    unsigned k = ((ti->addr >> 8) ^ (uint32_t)(uintptr_t)what) & 511; ULONGLONG now = GetTickCount64();
    if (seen[k].addr == ti->addr && seen[k].what == what && now - seen[k].t < 1000) return;
    seen[k].addr = ti->addr; seen[k].what = what; seen[k].t = now;
    if (InterlockedIncrement(&n) > 6000) return;
    const uint8_t *b = gp(ti->addr);
    printf("[tex128] flip %ld %s 0x%08x fmt 0x%02x linear %u gen %llu cached %llu first %02x%02x%02x%02x%02x%02x%02x%02x\n", rsx_flips, what, ti->addr, ti->fmt, ti->linear,
           (unsigned long long)g, (unsigned long long)have, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
}
/* The CPU rewrote [addr, addr+bytes) of a GPU-dirty surface after the surface's last draw, so memory is newer there than
 * the surface. Targets over 512x512 are never written back at the flip (rsx_gpu_sync), and a creation's paint job read
 * from the composite cache into memory such a target had held was drawn with the target's old picture: a podium kart
 * in another creation's paint (2026-10-31). */
/* A draw (or blit) into the surface: at its first one each frame, or the first since it was in step with memory, its
 * memory's generation is read exactly, so a later CPU write can be told from one made before the drawing. */
static void surf_drawn(surf_t *s) {
    if (!s->gpu_dirty || s->drawn_flip != rsx_flips) { s->dirty_gen = rsx_range_gen_now(s->addr, surf_bytes(s)); s->drawn_flip = rsx_flips; }
    SURF_SET_DIRTY(s); s->drawn_at = ++draw_clock; s->drawn_scan = rsx_ww_scans();
}
static int surf_cpu_newer(surf_t *s, uint32_t addr, uint32_t bytes) {
    if (!s->gpu_dirty) return 0;
    uint32_t lo = addr > s->addr ? addr : s->addr, e = s->addr + surf_dirty_bytes(s), hi = addr + bytes < e ? addr + bytes : e;
    if (hi <= lo) return 0;
    uint64_t g = surf_gen(s, lo, hi - lo, 0);
    return g > s->guest_gen && g > s->dirty_gen;
}
static ID3D11ShaderResourceView *tex_srv(int u, const rsx_texinfo_t *ti, uint32_t *is_surface, uint32_t *is_depth) {
    *is_surface = *is_depth = 0;
    if (ti->dims == 3) return tex3d_srv(u, ti);   /* before the surface lookup: a 2D surface can't fill a 3D slot */
    if (ti->dims == 6) return cube_srv(u, ti);
    { static long long wa = -1; static int n; if (wa < 0) { const char *e = getenv("MNR_D3D_TEXDUMP"); wa = e ? (long long)strtoul(e, NULL, 16) : 0; }
      if (wa && ti->addr == (uint32_t)wa && n++ < 5) printf("[d3d] tex_srv 0x%08x %ux%u fmt %02x dims %u levels %u bytes %u linear %u surf %p\n", ti->addr, ti->w, ti->h, ti->fmt, ti->dims, ti->levels, ti->bytes, ti->linear, (void *)surf_find(ti->addr, 0)); }
    /* A compressed (DXT) texture can't be what a render target holds: memory once rendered to and now holding a
     * picture (the creation thumbnails) showed the stale target's noise until the slot was reloaded. */
    int dxt = ti->fmt == 0x86 || ti->fmt == 0x87 || ti->fmt == 0x88;
    if (dxt) {   /* debug: MNR_THUMB_LOG=1 - a DXT texture whose memory holds raw A8R8G8B8 pixels (alpha ff every 4th byte) */
        static int tl = -1; if (tl < 0) tl = getenv("MNR_THUMB_LOG") != NULL;
        const uint8_t *b = gp(ti->addr);
        if (tl && b[0] == 0xff && b[4] == 0xff && b[8] == 0xff && b[12] == 0xff) {
            static uint32_t said[256]; unsigned k = (ti->addr >> 12) & 255;
            if (said[k] != ti->addr) { said[k] = ti->addr;
                printf("[thumb] DXT texture 0x%08x %ux%u fmt 0x%02x holds raw pixels (flip %ld)\n", ti->addr, ti->w, ti->h, ti->fmt, rsx_flips); }
        }
    }
    surf_t *s = dxt ? NULL : surf_find(ti->addr, 0);
    if (!s && !dxt) { s = surf_find(ti->addr, 1); if (s) *is_depth = 1; }
    int cpu_newer = s && surf_cpu_newer(s, ti->addr, ti->bytes);
    if (cpu_newer) { wb_why = 7; surf_writeback(s); }   /* (keeps what the CPU rewrote) */
    if (s && !cpu_newer && (s->gpu_dirty || surf_gen(s, s->addr, surf_bytes(s), 0) <= s->guest_gen)) {
        static int nlog, tl = -1; if (tl < 0) tl = getenv("MNR_D3D_TEXLOG") != NULL;
        if (tl && nlog < 200 && (s->w != ti->w * s->aa_x || s->h != ti->h * s->aa_y)) { nlog++;
            printf("[d3d] texture 0x%08x %ux%u fmt %02x read from surface %ux%u fmt %u%s\n", ti->addr, ti->w, ti->h, ti->fmt, s->w, s->h, s->rsx_fmt, s->depth ? " depth" : ""); }
        *is_surface = 1; s->last_use = ++use_clock; texlog(ti, "surface", s->guest_gen, s->gpu_dirty);
        /* A draw that samples the target it renders to (the terrain's tunnel/hole pass reads and writes its height
         * map): the RSX reads the memory as it was before the draw, but Direct3D can't bind one texture as both,
         * and silently gives the shader zeros. Read a copy taken now instead. */
        int bound = 0;
        for (int i = 0; i < 4; i++) if (s->rtv && bound_rtv[i] == s->rtv) bound = 1;
        int dbound = s->depth && s->dsv && bound_dsv == s->dsv;   /* (a depth buffer sampled while bound: left as is; copying it made shadows noisy) */
        if (bound || dbound) { static int nl;
            if (ENVSTR("MNR_D3D_FEEDBACK_LOG") && rsx_flips >= atol(ENVSTR("MNR_D3D_FEEDBACK_LOG")) && nl++ < 20000) printf("[d3d] flip %ld: draw samples its bound %s target 0x%08x %ux%u fmt %u\n", rsx_flips, s->depth ? "depth" : "colour", s->addr, s->w, s->h, s->rsx_fmt); }
        if (dbound) {   /* test: MNR_D3D_DEPTH_FB=<hex addr>,...: copy these depth buffers too when read while bound */
            const char *e = ENVSTR("MNR_D3D_DEPTH_FB"); char want[16]; if (e) snprintf(want, sizeof want, "%08x", s->addr);
            if (e && strstr(e, want)) bound = 1;
        }
        if (bound) {
            static int off = -1; if (off < 0) off = getenv("MNR_D3D_NO_FEEDBACK_COPY") != NULL;
            if (!off) {
                if (!s->fb_tex) {
                    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(s->tex, &d);
                    d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = 0; d.MiscFlags = 0; d.Usage = D3D11_USAGE_DEFAULT;
                    D3D11_SHADER_RESOURCE_VIEW_DESC vd; ID3D11ShaderResourceView_GetDesc(s->srv, &vd);
                    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &s->fb_tex))) s->fb_tex = NULL;
                    else if (FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)s->fb_tex, &vd, &s->fb_srv))) { ID3D11Texture2D_Release(s->fb_tex); s->fb_tex = NULL; }
                }
                if (s->fb_tex) {
                    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)s->fb_tex, (ID3D11Resource *)s->tex);
                    static int nl; if (nl++ < 5) printf("[d3d] draw samples its own target 0x%08x %ux%u fmt %u: reading a copy\n", s->addr, s->w, s->h, s->rsx_fmt);
                    return s->fb_srv;
                }
            }
        }
        return s->srv;
    }
    /* "write color buffers": a render target read back as a texture in another layout (format, size, offset)
     * must be in guest memory first. The terrain's 2048x2048 material mask is drawn on the GPU at load time. */
    int wrote = cpu_newer;
    /* (not for a DXT texture: rendering can't produce one, and writing an overlapping target back put its pixels over
     * the creation thumbnails, compressed into memory under the bottom rows of a 1280x720 target) */
    surf_t *wv[NSURF]; int wn = 0;
    surf_t *dl[NSURF]; int nd = dxt ? 0 : surf_dirty_list(dl);
    for (int i = 0; i < nd; i++) {
        surf_t *o = dl[i];
        if (o->tex && o->gpu_dirty && o->addr < ti->addr + ti->bytes && ti->addr < o->addr + surf_dirty_bytes(o)) {
            wv[wn++] = o;
        }
    }
    for (int i = 0, k = wb_sort(wv, wn); i < k; i++) {
        surf_t *o = wv[i];
        {
            { static int nl;   /* MNR_D3D_WBLOG: occurrences 200-239 (rare in normal frames, thousands while the ModSpot builds paint jobs) */
              if (ENVFLAG("MNR_D3D_WBLOG") && ++nl >= 200 && nl < 240) {
                printf("[d3d] texture 0x%08x %ux%u fmt %02x linear %u pitch %u bytes %u levels %u <- surface 0x%08x %ux%u fmt %u pitch %u swz %u aa %ux%u drawn rows %u%s%s\n",
                       ti->addr, ti->w, ti->h, ti->fmt, ti->linear, ti->pitch, ti->bytes, ti->levels, o->addr, o->w, o->h, o->rsx_fmt, o->pitch, o->swizzled,
                       o->aa_x, o->aa_y, o->dirty_h, o->depth ? " depth" : "", s == o ? " (same address, stale guest copy)" : ""); } }
            wb_why = 7; surf_writeback(o); wrote = 1;
        }
    }
    uint64_t g = wrote ? rsx_range_gen_now(ti->addr, ti->bytes) : rsx_range_gen(ti->addr, ti->bytes);
    dtex_t *hit = NULL, *victim = &dtex[0];
    static uint16_t dlast[4096][2];   /* the last two entries per (address, format, size) bucket: most lookups hit one (two textures
                                       * sharing a bucket and used in turn made every lookup scan all of dtex) */
    unsigned dh = ((ti->addr >> 7) ^ (ti->addr >> 19) ^ ti->fmt * 31u ^ ti->w * 7u ^ ti->h) & 4095;
#define DTEX_MATCH(t) ((t)->tex && (t)->addr == ti->addr && (t)->fmt == ti->fmt && (t)->w == ti->w && (t)->h == ti->h && (t)->pitch == ti->pitch && (t)->linear == ti->linear && (t)->levels == ti->levels)
    if (DTEX_MATCH(&dtex[dlast[dh][0]])) hit = &dtex[dlast[dh][0]];
    else if (DTEX_MATCH(&dtex[dlast[dh][1]])) { hit = &dtex[dlast[dh][1]]; uint16_t t0 = dlast[dh][0]; dlast[dh][0] = dlast[dh][1]; dlast[dh][1] = t0; }
    else for (int i = 0; i < NDTEX; i++) {
        dtex_t *t = &dtex[i];
        if (DTEX_MATCH(t)) { hit = t; dlast[dh][1] = dlast[dh][0]; dlast[dh][0] = (uint16_t)i; break; }
        if (!t->tex) { if (victim->tex) victim = t; }
        else if (victim->tex && t->last_use < victim->last_use) victim = t;
    }
#undef DTEX_MATCH
    /* Safety net: a texture can be uploaded before the game finished writing it, and that later write was sometimes
     * not seen (garbage thumbnails, noise on loading screens). Textures are sampled now and then (512 bytes,
     * rsxc_tex_due) and reloaded when the sample changed. MNR_TEX_CHECK=1: every texture (4096 samples), and reports. */
    static int check = -1; if (check < 0) check = getenv("MNR_TEX_CHECK") != NULL;
    /* (once a frame: the 512 scattered reads at every use were a third of the RSX thread's time in races) */
    /* (each texture every 4th frame, staggered by address: 512 scattered reads are 512 cache misses, and a frame
     * samples hundreds of textures; a write seen by write-watch still reloads at once, a missed one within 4 frames) */
    int sampled = !hit || g > hit->gen || (check ? hit->sample_flip != rsx_flips : rsxc_tex_due(ti, hit->sample_flip));
    /* (not over a page a render target protects: the read faulted, wrote the target back and, after three, made it
     * written back at every frame sync - a 256x256 target and its depth buffer cost the RSX thread a quarter of a race) */
    if (sampled && prot_page && ti->bytes)
        for (uint32_t p = ti->addr >> 12, pe = (ti->addr + ti->bytes - 1) >> 12; p <= pe; p++) if (prot_page[p]) { sampled = 0; break; }
    uint64_t sample = sampled ? rsxc_tex_sample(ti, check) : 0;   /* never 0 when sampled: 0 = not sampled */
    {
        if (sampled && hit) {
            uint64_t h = sample;
            if (hit->hash && h != hit->hash && g <= hit->gen) {
                if (check) {
                static volatile long n; if (InterlockedIncrement(&n) <= 40) {
                    uint32_t e[64], sz[64]; int nr = gcm_io_regions(e, sz, 64), in = ti->addr >= 0xC0000000u && ti->addr < RSX_LOCAL_BASE + RSX_LOCAL_BYTES;
                    for (int i = 0; i < nr && !in; i++) in = ti->addr >= e[i] && ti->addr < e[i] + sz[i];
                    printf("[texstale] 0x%08x %ux%u fmt 0x%02x linear %u: bytes changed, no write seen (gen %llu, page gen %llu, in scanned memory: %s, %d io regions)\n",
                           ti->addr, ti->w, ti->h, ti->fmt, ti->linear, (unsigned long long)hit->gen, (unsigned long long)rsx_range_gen_now(ti->addr, ti->bytes), in ? "yes" : "NO", nr);
                }
                }
                rsxc_tex_changed(ti, hit->gen);
                g = hit->gen + 1;   /* reload it */
            }
            hit->hash = h; hit->sample_flip = rsx_flips;
        }
    }
    if (hit && g <= hit->gen) { hit->last_use = ++use_clock; texlog(ti, "cached", g, hit->gen); return hit->srv; }
    texlog(ti, hit ? "reload" : "new", g, hit ? hit->gen : 0);
    if (!hit) {
        hit = victim; dlast[dh][1] = dlast[dh][0]; dlast[dh][0] = (uint16_t)(victim - dtex);
        if (hit->tex) { ID3D11ShaderResourceView_Release(hit->srv); ID3D11Texture2D_Release(hit->tex); }
        memset(hit, 0, sizeof *hit);
        hit->addr = ti->addr; hit->fmt = ti->fmt; hit->w = ti->w; hit->h = ti->h; hit->pitch = ti->pitch; hit->linear = ti->linear; hit->isf = ti->is_float;
        hit->levels = ti->levels ? ti->levels : 1;
        D3D11_TEXTURE2D_DESC d = {ti->w, ti->h, hit->levels, 1, ti->is_float ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                  D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &hit->tex))) { memset(hit, 0, sizeof *hit); return NULL; }
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)hit->tex, NULL, &hit->srv);
    }
    { static long long dumpa = -1; if (dumpa < 0) { const char *e = getenv("MNR_D3D_TEXDUMP"); dumpa = e ? (long long)strtoul(e, NULL, 16) : 0; }   /* debug: raw bytes of one texture */
      if (dumpa && ti->addr == (uint32_t)dumpa) { char nm[64]; snprintf(nm, sizeof nm, "tex_%08x_%ux%u_f%02x.raw", ti->addr, ti->w, ti->h, ti->fmt); FILE *f = fopen(nm, "wb"); if (f) { fwrite(gp(ti->addr), 1, ti->bytes, f); fclose(f); } } }
    double t0 = now_s(); rsx_gpu_uploads++;
    size_t px = (size_t)ti->w * ti->h * (ti->is_float ? 16 : 4);
    void *buf = malloc(px);
    for (uint32_t l = 0; l < hit->levels; l++) {
        uint32_t lw = ti->w >> l ? ti->w >> l : 1;
        rsx_tex_decode_level(u, l, buf);
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)hit->tex, l, NULL, buf, lw * (ti->is_float ? 16 : 4), 0);
    }
    free(buf);
    hit->gen = g; hit->last_use = ++use_clock; hit->hash = sample; hit->sample_flip = rsx_flips;   /* the sample taken with this upload (0: not sampled) */
    {   /* debug: MNR_TEX_LOG=1 logs the uploads of thumbnail-sized textures (64..256 texels a side) */
        static int tl = -1; if (tl < 0) tl = getenv("MNR_TEX_LOG") != NULL;
        static volatile long n;
        if (tl && ti->w >= 64 && ti->w <= 256 && ti->h >= 64 && ti->h <= 256 && InterlockedIncrement(&n) <= 600) {
            const uint8_t *b = gp(ti->addr);
            printf("[texup] flip %ld 0x%08x %ux%u fmt 0x%02x linear %u pitch %u levels %u gen %llu sample %016llx first %02x%02x%02x%02x%02x%02x%02x%02x\n",
                   rsx_flips, ti->addr, ti->w, ti->h, ti->fmt, ti->linear, ti->pitch, ti->levels, (unsigned long long)g,
                   (unsigned long long)sample, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
        }
    }
    rsx_gpu_upload_s += now_s() - t0;
    return hit->srv;
}
static D3D11_TEXTURE_ADDRESS_MODE wrap_mode(uint32_t m) {
    switch (m) { case 1: return D3D11_TEXTURE_ADDRESS_WRAP; case 2: return D3D11_TEXTURE_ADDRESS_MIRROR;
    case 4: return D3D11_TEXTURE_ADDRESS_BORDER; case 6: case 7: case 8: return D3D11_TEXTURE_ADDRESS_MIRROR_ONCE; default: return D3D11_TEXTURE_ADDRESS_CLAMP; }
}
static ID3D11SamplerState *sampler(const rsx_texinfo_t *ti) {
    D3D11_SAMPLER_DESC d = {0};
    /* RSX min filter: 1 nearest, 2 linear, 3 nearest/mip nearest, 4 linear/mip nearest, 5 nearest/mip linear, 6 linear/mip linear */
    uint32_t mf = ti->min_filter;
    int min_lin = mf == 2 || mf == 4 || mf == 6 || mf == 7, mip_lin = mf == 5 || mf == 6 || mf == 7, mag_lin = ti->mag_linear;
    d.Filter = (D3D11_FILTER)((min_lin ? 0x10 : 0) | (mag_lin ? 0x04 : 0) | (mip_lin ? 0x01 : 0));
    if (mf <= 2) d.MaxLOD = 0;   /* no mip filtering: level 0 only */
    d.AddressU = wrap_mode(ti->wrap_s); d.AddressV = wrap_mode(ti->wrap_t); d.AddressW = wrap_mode(ti->wrap_r);
    d.MaxAnisotropy = 1; d.ComparisonFunc = D3D11_COMPARISON_NEVER;
    if (mf > 2) d.MaxLOD = D3D11_FLOAT32_MAX;
    {   /* MNR_ANISO=2..16: anisotropic filtering for linearly filtered, mipmapped textures (sharper at grazing angles) */
        static int an = -1; if (an < 0) { const char *e = getenv("MNR_ANISO"); an = e ? atoi(e) : 0; if (an > 16) an = 16; if (an > 1) printf("[d3d] anisotropic filtering x%d\n", an); }
        if (an > 1 && min_lin && mf > 2) { d.Filter = D3D11_FILTER_ANISOTROPIC; d.MaxAnisotropy = (UINT)an; }
    }
    { static int l0 = -1; if (l0 < 0) l0 = getenv("MNR_D3D_LOD0") != NULL; if (l0) d.MaxLOD = 0; }   /* debug: base level only */
    uint64_t k = rsxc_hash64(&d, sizeof d, 17);   /* (state keys: in memory only, hashed 8 bytes at a time) */
    ID3D11SamplerState *s = state_cache_get(k);
    if (!s) { ID3D11Device_CreateSamplerState(dev, &d, &s); state_cache_put(k, s); }
    return s;
}

static ID3D11SamplerState *shadow_sampler(const rsx_texinfo_t *ti, uint32_t zfunc) {   /* comparison sampler for depth textures */
    D3D11_SAMPLER_DESC d = {0};
    d.Filter = ti->mag_linear ? D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT : D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
    d.AddressU = wrap_mode(ti->wrap_s); d.AddressV = wrap_mode(ti->wrap_t); d.AddressW = wrap_mode(ti->wrap_r);
    /* the RSX compares the stored depth against the reference (texel OP ref); D3D compares ref OP texel:
     * swap the operand order (LESS <-> GREATER, LEQUAL <-> GEQUAL). Unswapped, every surface the shadow
     * map covered was in shadow except under the objects casting it. MNR_D3D_SHADOW_NOSWAP=1: old behaviour */
    static int noswap = -1; if (noswap < 0) noswap = getenv("MNR_D3D_SHADOW_NOSWAP") != NULL;
    if (!noswap) { static const uint8_t sw[8] = {0, 4, 2, 6, 1, 5, 3, 7}; zfunc = sw[zfunc & 7]; }
    d.MaxAnisotropy = 1; d.ComparisonFunc = (D3D11_COMPARISON_FUNC)((zfunc & 7) + 1);   /* RSX NEVER..ALWAYS = 0..7, D3D 1..8 */
    d.MaxLOD = 0;
    uint64_t k = rsxc_hash64(&d, sizeof d, 19);
    ID3D11SamplerState *s = state_cache_get(k);
    if (!s) { ID3D11Device_CreateSamplerState(dev, &d, &s); state_cache_put(k, s); }
    return s;
}

/* ------------------------------------------------------------------ state */
/* created state objects by descriptor hash (kept for the whole run) */
static struct { uint64_t key; void *obj; } state_cache[4096];
static void *state_cache_get(uint64_t k) {
    for (unsigned i = (unsigned)(k & 4095), n = 0; n < 4096; n++, i = (i + 1) & 4095) {
        if (state_cache[i].key == k) return state_cache[i].obj;
        if (!state_cache[i].key) return NULL;
    }
    return NULL;
}
static void state_cache_put(uint64_t k, void *o) {
    for (unsigned i = (unsigned)(k & 4095), n = 0; n < 4096; n++, i = (i + 1) & 4095)
        if (!state_cache[i].key) { state_cache[i].key = k; state_cache[i].obj = o; return; }
}
static D3D11_BLEND blend_factor(uint32_t f, int alpha) {
    switch (f) {
    case 0: return D3D11_BLEND_ZERO; case 1: return D3D11_BLEND_ONE;
    case 0x300: return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case 0x301: return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case 0x302: return D3D11_BLEND_SRC_ALPHA; case 0x303: return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x304: return D3D11_BLEND_DEST_ALPHA; case 0x305: return D3D11_BLEND_INV_DEST_ALPHA;
    case 0x306: return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case 0x307: return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case 0x308: return D3D11_BLEND_SRC_ALPHA_SAT;
    case 0x8001: case 0x8003: return D3D11_BLEND_BLEND_FACTOR;
    case 0x8002: case 0x8004: return D3D11_BLEND_INV_BLEND_FACTOR;
    default: return D3D11_BLEND_ONE;
    }
}
static D3D11_BLEND_OP blend_op(uint32_t e) {
    switch (e) { case 0x800A: return D3D11_BLEND_OP_SUBTRACT; case 0x800B: return D3D11_BLEND_OP_REV_SUBTRACT;
    case 0x8007: return D3D11_BLEND_OP_MIN; case 0x8008: return D3D11_BLEND_OP_MAX; default: return D3D11_BLEND_OP_ADD; }
}
static D3D11_STENCIL_OP stencil_op(uint32_t o) {
    switch (o) { case 0: return D3D11_STENCIL_OP_ZERO; case 0x1E01: return D3D11_STENCIL_OP_REPLACE; case 0x1E02: return D3D11_STENCIL_OP_INCR_SAT;
    case 0x1E03: return D3D11_STENCIL_OP_DECR_SAT; case 0x150A: return D3D11_STENCIL_OP_INVERT; case 0x8507: return D3D11_STENCIL_OP_INCR;
    case 0x8508: return D3D11_STENCIL_OP_DECR; default: return D3D11_STENCIL_OP_KEEP; }
}
static D3D11_COMPARISON_FUNC cmp(uint32_t f) { return (D3D11_COMPARISON_FUNC)((f & 0xF) + 1); }

static uint64_t last_blend, last_depth, last_raster;   /* reset when presentation changes state */
static void apply_states(int nrt, uint32_t fmt0) {
    rsxc_state_t st; rsxc_state(&st, fmt0);   /* (the registers, decoded: rsx_gpu_common.c) */
    D3D11_BLEND_DESC bd = {0};
    bd.IndependentBlendEnable = FALSE;
    D3D11_RENDER_TARGET_BLEND_DESC *r = &bd.RenderTarget[0];
    r->BlendEnable = (BOOL)st.blend_en;
    r->SrcBlend = blend_factor(st.src_rgb, 0); r->DestBlend = blend_factor(st.dst_rgb, 0); r->BlendOp = blend_op(st.eq_rgb);
    r->SrcBlendAlpha = blend_factor(st.src_a, 1); r->DestBlendAlpha = blend_factor(st.dst_a, 1); r->BlendOpAlpha = blend_op(st.eq_a);
    r->RenderTargetWriteMask = (UINT8)st.wmask;   /* (the same bit order) */
    uint32_t bc = st.blend_color;
    uint64_t kb = rsxc_hash64(&bd, sizeof bd, rsxc_fnv(&bc, 4, 7));
    if (kb != last_blend) {
        ID3D11BlendState *bs = state_cache_get(kb);
        if (!bs) { ID3D11Device_CreateBlendState(dev, &bd, &bs); state_cache_put(kb, bs); }
        float bf[4] = {((bc >> 16) & 255) / 255.f, ((bc >> 8) & 255) / 255.f, (bc & 255) / 255.f, (bc >> 24) / 255.f};
        ID3D11DeviceContext_OMSetBlendState(ctx, bs, bf, 0xFFFFFFFF);
        last_blend = kb;
    }
    (void)nrt;

    D3D11_DEPTH_STENCIL_DESC dd = {0};
    dd.DepthEnable = (BOOL)st.depth_en;
    dd.DepthWriteMask = st.depth_write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = cmp(st.depth_func);   /* (a depth write with the test off: enabled, ALWAYS) */
    /* (D3D11 has one stencil read/write mask for both faces, as the RSX) */
    dd.StencilEnable = (BOOL)st.stencil_en;
    dd.StencilReadMask = (UINT8)st.stencil_read; dd.StencilWriteMask = (UINT8)st.stencil_write;
    dd.FrontFace.StencilFunc = cmp(st.front.func); dd.FrontFace.StencilFailOp = stencil_op(st.front.fail);
    dd.FrontFace.StencilDepthFailOp = stencil_op(st.front.zfail); dd.FrontFace.StencilPassOp = stencil_op(st.front.zpass);
    dd.BackFace.StencilFunc = cmp(st.back.func); dd.BackFace.StencilFailOp = stencil_op(st.back.fail);
    dd.BackFace.StencilDepthFailOp = stencil_op(st.back.zfail); dd.BackFace.StencilPassOp = stencil_op(st.back.zpass);
    uint32_t sref = st.stencil_ref;
    uint64_t kd = rsxc_hash64(&dd, sizeof dd, rsxc_fnv(&sref, 4, 11));
    if (kd != last_depth) {
        ID3D11DepthStencilState *ds = state_cache_get(kd);
        if (!ds) { ID3D11Device_CreateDepthStencilState(dev, &dd, &ds); state_cache_put(kd, ds); }
        ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds, sref);
        last_depth = kd;
    }

    D3D11_RASTERIZER_DESC rd = {0};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = st.cull == 1 ? D3D11_CULL_FRONT : st.cull == 2 ? D3D11_CULL_BACK : D3D11_CULL_NONE;
    rd.FrontCounterClockwise = (BOOL)st.front_ccw;
    rd.DepthClipEnable = FALSE;
    if (st.offset_en) { rd.SlopeScaledDepthBias = st.offset_factor; rd.DepthBias = (INT)st.offset_bias; }
    rd.ScissorEnable = TRUE;
    uint64_t kr = rsxc_hash64(&rd, sizeof rd, 13);
    if (kr != last_raster) {
        ID3D11RasterizerState *rs = state_cache_get(kr);
        if (!rs) { ID3D11Device_CreateRasterizerState(dev, &rd, &rs); state_cache_put(kr, rs); }
        ID3D11DeviceContext_RSSetState(ctx, rs);
        last_raster = kr;
    }
}

/* ------------------------------------------------------------------ render target binding */
typedef struct { surf_t *color[4]; int ncolor; surf_t *depth; uint32_t w, h, aax, aay; int clip_x0, clip_y0, clip_x1, clip_y1; float sx, sy; } rt_t;   /* sx, sy: texture / game pixels */
/* MNR_D3D_TGTLOG (debug): log the draws into the colour target at <hex address>, or into any <w>x<h> one */
static int tgtlog_match(const rt_t *rt) {
    static int mode = -1; static uint32_t a, w, h;
    if (mode < 0) {
        const char *e = getenv("MNR_D3D_TGTLOG"); mode = 0;
        if (e && strchr(e, 'x') && sscanf(e, "%ux%u", &w, &h) == 2) mode = 2;
        else if (e) { a = (uint32_t)strtoul(e, NULL, 16); mode = 1; }
    }
    if (!mode || !rt->ncolor) return 0;
    return mode == 1 ? rt->color[0]->addr == a : rt->color[0]->w == w && rt->color[0]->h == h;
}
/* need_depth: 0 none, 1 read and write, 2 read only (depth/stencil tested, nothing written): the read-only view, so the
 * draw can also sample the buffer (the water reads the scene depth for its thickness; with the buffer bound for
 * writing Direct3D hands the shader zeros, which turned the sea white). A run of such draws (the transparent pass)
 * keeps one binding. */
static int bind_targets(rt_t *rt, int need_depth) {
    memset(rt, 0, sizeof *rt);
    rsxc_targets_t t; int ok = rsxc_targets(&t);   /* (the SURFACE_* registers, decoded: rsx_gpu_common.c) */
    uint32_t cf = t.cf, zf = t.zf, sw = t.swizzled, n = t.n, target = t.target;
    rt->aax = t.aax; rt->aay = t.aay;
    if (!ok) return 0;
    rt->w = t.w; rt->h = t.h;
    ID3D11RenderTargetView *rtv[4] = {0};
    for (uint32_t i = 0; i < n; i++) {
        uint32_t addr = t.addr[i];
        surf_t *s = surf_get(addr, 0, cf, rt->w, rt->h, t.pitch[i], rt->aax, rt->aay, (int)sw);
        {   static long long ta = -2; static int tn; if (ta == -2) { const char *e = getenv("MNR_D3D_TRACE_ADDR"); ta = e ? (long long)strtoull(e, NULL, 16) : -1; }
            if (ta >= 0 && addr <= (uint32_t)ta && (uint32_t)ta < addr + t.pitch[i] * rt->h && tn++ < 400) {
                printf("[trace] flip %ld target 0x%08x (mrt %u/%u target 0x%x) %ux%u fmt %u pitch %u\n", rsx_flips, addr, i, n, target, rt->w, rt->h, cf, t.pitch[i]); } }
        if (!s) continue;
        rt->color[rt->ncolor++] = s; rtv[i] = s->rtv; surf_drawn(s);
        {   /* MNR_D3D_TARGETS_AT=<flip>[,<flip>...]: the sequence of colour targets drawn into during those frames (debug) */
            static const char *e = (const char *)1; if (e == (const char *)1) e = getenv("MNR_D3D_TARGETS_AT");
            static uint32_t last; static long lastf = -1;
            if (e) { char b[16]; snprintf(b, sizeof b, "%ld", rsx_flips);
                const char *p = strstr(e, b);
                if (p && (p == e || p[-1] == ',') && (p[strlen(b)] == 0 || p[strlen(b)] == ',') && (s->addr != last || lastf != rsx_flips)) {
                    printf("[targets] flip %ld target 0x%08x %ux%u fmt %u FP 0x%x\n", rsx_flips, s->addr, s->w, s->h, s->rsx_fmt, REG(0x08E4));
                    last = s->addr; lastf = rsx_flips; } }
        }
    }
    ID3D11DepthStencilView *dsv = NULL;
    if (zf && need_depth) {   /* a depth buffer only when depth or stencil is used: the zeta registers are often stale otherwise */
        surf_t *s = surf_get(t.zaddr, 1, zf, rt->w, rt->h, t.zpitch, rt->aax, rt->aay, (int)sw);
        if (s && rt->ncolor && (s->pw * rt->color[0]->w != rt->color[0]->pw * s->w || s->ph * rt->color[0]->h != rt->color[0]->ph * s->h)) s = NULL;   /* (another scale: not usable together) */
        if (s) { rt->depth = s; dsv = need_depth == 2 && s->dsv_ro ? s->dsv_ro : s->dsv; surf_drawn(s); }
    }
    {   surf_t *f0 = rt->ncolor ? rt->color[0] : rt->depth;
        rt->sx = f0 ? (float)f0->pw / f0->w : 1.0f; rt->sy = f0 ? (float)f0->ph / f0->h : 1.0f; }
    D3D11_VIEWPORT vp = {0, 0, rt->w * rt->sx, rt->h * rt->sy, 0, 1};
    if (!bound_valid || memcmp(rtv, bound_rtv, sizeof rtv) || dsv != bound_dsv) {
        /* a resource can't be bound as a target and a texture at once: unbind textures first */
        ID3D11ShaderResourceView *none[16] = {0};
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 16, none); dstate_invalidate();
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 4, rtv, dsv);
        memcpy(bound_rtv, rtv, sizeof rtv); bound_dsv = dsv;
        if (!bound_valid) memset(&bound_sc, 0xFF, sizeof bound_sc);
        bound_valid = 1; bound_vp.Width = -1;
    }
    if (memcmp(&vp, &bound_vp, sizeof vp)) { ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp); bound_vp = vp; }
    rt->clip_x0 = t.clip_x0; rt->clip_x1 = t.clip_x1; rt->clip_y0 = t.clip_y0; rt->clip_y1 = t.clip_y1;
    D3D11_RECT sc = {(LONG)(rt->clip_x0 * rt->sx), (LONG)(rt->clip_y0 * rt->sy), (LONG)ceilf(rt->clip_x1 * rt->sx), (LONG)ceilf(rt->clip_y1 * rt->sy)};
    if (memcmp(&sc, &bound_sc, sizeof sc)) { ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sc); bound_sc = sc; }
    {   /* rows this draw can touch (target clip and scissor; not the viewport register, which the renderer does not apply): see surf_t.dirty_h */
        surf_t *all[5] = {rt->color[0], rt->color[1], rt->color[2], rt->color[3], rt->depth};
        for (int i = 0; i < 5; i++) if (all[i]) {
            all[i]->draw_seq++; all[i]->drawn_at = ++draw_clock;
            uint32_t yb = rt->clip_y1 > 0 ? (uint32_t)rt->clip_y1 : all[i]->h;
            if (yb > all[i]->h) yb = all[i]->h;
            if (yb > all[i]->dirty_h) all[i]->dirty_h = yb;
        }
    }
    return rt->ncolor || rt->depth;
}

/* ------------------------------------------------------------------ draw */
static const fp_insn_t *fp_prog;   /* this draw's decoded fragment program (rsxc_fp_cached) */
static const D3D11_PRIMITIVE_TOPOLOGY topo_d3d[3] = {D3D11_PRIMITIVE_TOPOLOGY_POINTLIST, D3D11_PRIMITIVE_TOPOLOGY_LINELIST, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST};   /* RSXC_TOPO_* */

typedef rsx_gpu_draw_cb_t draw_cb_t;   /* (the layouts rsx_hlsl.c declares: rsx_gpu.h) */
typedef rsx_gpu_fpd_cb_t fpd_cb_t;

static void save_surface_bmp(surf_t *s, const char *name);
/* MNR_D3D_DROPLOG=<from flip>: draws the backend drops before drawing, with the reason (debug) */
#define droplog rsxc_droplog
int rsx_gpu_draw(unsigned prim, const uint32_t *elems, uint32_t nelems) {
    if (!dev || failed) return 0;
    { static long skip = -1; if (skip < 0) { const char *e = getenv("MNR_D3D_SKIP_TARGET"); skip = e ? (long)strtoul(e, NULL, 16) : 0; }   /* debug: drop draws into one colour target (offset) */
      if (skip && REG(0x0210) == (uint32_t)skip) return 1; }
    { static int nz = -1; if (nz < 0) nz = getenv("MNR_D3D_SKIP_ZPREPASS") != NULL; if (nz && REG(0x0324) == 0 && (REG(0x0A74) & 1)) return 1; }   /* debug */
    { static int op = -1; if (op < 0) op = getenv("MNR_D3D_ONLYPROPS") != NULL;   /* debug: only draws with attribute 14 as UB256 (the prop batches) */
      if (op && (REG(0x0210) & 0x0FFFFFFF) == 0x0e2d0000 && !(((REG(0x1740 + 4 * 14) >> 4) & 15) && (REG(0x1740 + 4 * 14) & 15) == 7 && (REG(0x1FF0) >> 14 & 1))) return 1; }
    if (rsxc_zq_running) rsx_gpu_zq_draws++;
    static long zqfrom = -2; if (zqfrom == -2) { const char *e = getenv("MNR_D3D_ZQLOG"); zqfrom = e ? atol(e) : -1; }
    int zql = zqfrom >= 0 && rsx_flips >= zqfrom;
    if (zql && rsxc_zq_running) { static int n; if (n++ < 40) printf("[zq] draw prim %u n %u target 0x%x colormask 0x%08x ztest %u zfunc 0x%x zwrite %u cull %u/0x%x vscale (%g %g %g) voff (%g %g %g) clip h 0x%x v 0x%x\n",
        prim, nelems, REG(0x0210), REG(0x0324), REG(0x0A74) & 1, REG(0x0A6C), REG(0x0A70) & 1, REG(0x183C) & 1, REG(0x1830),
        u2f(REG(0x0A30)), u2f(REG(0x0A34)), u2f(REG(0x0A38)), u2f(REG(0x0A20)), u2f(REG(0x0A24)), u2f(REG(0x0A28)), REG(0x0394), REG(0x0398)); }
    rt_t rt;
    int zuse = (REG(0x0A74) & 1) || (REG(0x0328) & 1);
    int zwrite = ((REG(0x0A74) & 1) && (REG(0x0A70) & 1)) || ((REG(0x0328) & 1) && ((REG(0x0348) & 1) ||   /* two-sided stencil: taken as writing */
                 ((REG(0x032C) & 0xFF) && (REG(0x033C) != 0x1E00 || REG(0x0340) != 0x1E00 || REG(0x0344) != 0x1E00))));
    { static int off = -1; if (off < 0) off = getenv("MNR_D3D_NO_RO_DEPTH") != NULL; if (off) zwrite = 1; }
    if (!bind_targets(&rt, zuse ? (zwrite ? 1 : 2) : 0)) { if (zql && rsxc_zq_running) printf("[zq]   -> no targets\n"); droplog("no targets", prim, nelems, REG(0x0208)); return 1; }
    if (fxaa_on() && rt.ncolor && rt.color[0]->w == 1280 && rt.color[0]->h == 720 && !rt.color[0]->swizzled) {   /* (surf_fxaa) */
        surf_t *o = rt.color[0];
        if (!rsxc_vp_ui(REG(0x1EA0) & 511)) { scene_addr = o->addr; scene_flip = rsx_flips; }
        else if (scene_flip == rsx_flips && scene_addr == o->addr && !(fxaa_flip == rsx_flips && fxaa_addr == o->addr) && surf_fxaa(o)) {
            fxaa_addr = o->addr; fxaa_flip = rsx_flips;
            if (!bind_targets(&rt, zuse ? (zwrite ? 1 : 2) : 0)) return 1;
        }
    }
    /* shaders still compiling in the background: the main scene skips this draw, other targets wait (see rsxc_sh_submit) */
    rsxc_sh_skip = 0; rsxc_sh_wait_pending = !(rt.ncolor && rt.color[0]->w >= 1280 && rt.color[0]->h >= 720);
    ID3D11VertexShader *vs = get_vs();
    uint32_t ctl = REG(0x1D60);
    uint32_t fp_addr = rsx_fp_addr();
    {   /* MNR_D3D_DRAWLOG=<from flip>: every draw into a 2560-wide target (the main scene): shader programs and key state (debug) */
        static long from = -2; if (from == -2) { const char *e = getenv("MNR_D3D_DRAWLOG"); from = e ? atol(e) : -1; }
        if (from >= 0 && rsx_flips >= from && rsx_flips < from + 400)
            printf("[draw] flip %ld tgt 0x%x fp 0x%x vp %u n %u blend %u cm 0x%x zt %u tex0 0x%x eye %.1f %.1f %.1f\n", rsx_flips, rt.ncolor ? rt.color[0]->addr : 0, REG(0x08E4), REG(0x1EA0) & 511, nelems, REG(0x0310) & 1, REG(0x0324), REG(0x0A74) & 1,
                   (REG(0x1A0C) >> 31) ? REG(0x1A00) : 0, u2f(rsx_vpc[293][0]), u2f(rsx_vpc[293][1]), u2f(rsx_vpc[293][2]));
    }
    int nfp = rsxc_fp_cached(fp_addr, &fp_prog), nconst = 0;
    {   /* MNR_FPC_VERIFY=1 (debug): compare the cached program with a fresh decode */
        static int v = -1; static fp_insn_t *fresh; static long draws, bad;
        if (v < 0) { v = getenv("MNR_FPC_VERIFY") != NULL; if (v) fresh = malloc(sizeof(fp_insn_t) * FP_MAX_INSNS); }
        if (v) { int n2 = fp_decode(fp_addr, fresh, FP_MAX_INSNS); draws++;
                 if (n2 != nfp || memcmp(fresh, fp_prog, sizeof(fp_insn_t) * nfp)) { if (bad++ < 5) printf("[fpc] MISMATCH at fp 0x%08x (n %d vs %d)\n", fp_addr, nfp, n2); }
                 if (draws % 200000 == 0) printf("[fpc] %ld draws checked, %ld mismatches\n", draws, bad); }
    }
    uint8_t dims[16];
    rsx_texinfo_t ti[16]; int ten[16];
    for (int u = 0; u < 16; u++) {
        ten[u] = rsx_tex_info(u, &ti[u]); dims[u] = ten[u] ? (uint8_t)ti[u].dims : 2;
        /* depth formats (DEPTH24_D8/DEPTH16, float or not) on a depth surface: the RSX compares the coordinate's
         * r with the stored depth (shadow maps) and returns 0/1, with the function in TEXTURE_ADDRESS bits 28..31 */
        if (ten[u] && ti[u].dims == 2 && ti[u].fmt >= 0x90 && ti[u].fmt <= 0x93 && surf_find(ti[u].addr, 1)) dims[u] |= 0x80;
    }
    {   /* MNR_D3D_FPDUMP_TEX=<hex texture 0 address>: dump the fragment program of draws with that texture (debug) */
        static long long dt = -2; if (dt == -2) { const char *e = getenv("MNR_D3D_FPDUMP_TEX"); dt = e ? (long long)strtoull(e, NULL, 16) : -1; }
        if (dt >= 0 && ten[0] && ti[0].addr == (uint32_t)dt) fpdump_want = REG(0x08E4);
    }
    int watch_hit = 0;
    {   /* MNR_D3D_WATCHDRAW=<w>,<h>,<fmt>[,<count>]: at the first blended draw whose texture 0 has that size and format
         * (and that many elements), its fragment program, HLSL and every texture unit to watch_draw.txt (debug) */
        static int ww = -2, wh, wf, wc, wb = 1, done; static uint32_t dumped[4]; if (ww == -2) { const char *e = getenv("MNR_D3D_WATCHDRAW"); ww = -1; if (e) { wc = 0; sscanf(e, "%i,%i,%i,%i,%i", &ww, &wh, &wf, &wc, &wb); } }   /* <blend>: 1 blended (default), 0 not, -1 either */
        if (ww > 0 && ten[0] && (int)ti[0].w == ww && (int)ti[0].h == wh && (int)ti[0].fmt == wf && (wb < 0 || (int)(REG(0x0310) & 1) == wb) && (!wc || (int)nelems == wc)) {
            static long from = -2; if (from == -2) { const char *e = getenv("MNR_D3D_WATCH_FROM"); from = e ? atol(e) : 0; }   /* from that flip on */
            static int wn = -2; if (wn == -2) { const char *e = getenv("MNR_D3D_WATCH_NFP"); wn = e ? atoi(e) : 0; }   /* only programs that long */
            watch_hit = rsx_flips >= from && (!wn || nfp == wn);
        }
        if (watch_hit && done < 4 && REG(0x08E4) != dumped[0] && REG(0x08E4) != dumped[1] && REG(0x08E4) != dumped[2]) {   /* the first 4 programs */
            dumped[done] = REG(0x08E4); char wn[32]; snprintf(wn, sizeof wn, "watch_draw_%d.txt", done++); FILE *f = fopen(wn, "w"); char *src = malloc(1 << 20); int nc = 0;
            if (f && src) {
                fprintf(f, "flip %ld FP 0x%x ctl 0x%08x n %u target 0x%x prim %u colormask 0x%08x depth %u/%u func 0x%x\n", rsx_flips, REG(0x08E4), ctl, nelems, rt.ncolor ? rt.color[0]->addr : 0,
                        prim, REG(0x0324), REG(0x0A74) & 1, REG(0x0A70) & 1, REG(0x0A6C));
                for (int a = 0; a < 16; a++) { uint32_t fa = REG(0x1740 + 4 * a); if (!((fa >> 4) & 15) || !(REG(0x1FF0) >> a & 1)) continue;
                    uint32_t off = REG(0x1680 + 4 * a); fprintf(f, "attr %d type %u size %u stride %u offset 0x%08x (%s)", a, fa & 15, (fa >> 4) & 15, (fa >> 8) & 255, off & 0x7FFFFFFF, off >> 31 ? "main" : "local");
                    uint32_t ea = (off >> 31) ? gcm_io_to_ea_pub(off & 0x7FFFFFFF) : RSX_LOCAL_BASE + (off & 0x7FFFFFFF);
                    const uint8_t *p = gp(ea); fprintf(f, " first bytes"); for (int k = 0; k < 16; k++) fprintf(f, " %02x", p[k]); fprintf(f, "\n"); }
                for (int u = 0; u < 16; u++) if (ten[u]) { surf_t *cs = surf_find(ti[u].addr, 0), *ds = surf_find(ti[u].addr, 1);
                    fprintf(f, "tex%d addr 0x%08x %ux%u fmt 0x%x dims %u remap 0x%x wrap %u/%u unnorm %u levels %u%s%s\n", u, ti[u].addr, ti[u].w, ti[u].h, ti[u].fmt, dims[u], ti[u].remap, ti[u].wrap_s, ti[u].wrap_t, ti[u].unnorm, ti[u].levels,
                            cs ? " [colour surface]" : "", ds ? " [depth surface]" : ""); }
                char b2[512]; for (int i = 0; i < nfp; i++) { fp_disasm(&fp_prog[i], b2, sizeof b2); fprintf(f, "%3d: %s\n", i, b2); }
                {   uint32_t st = REG(0x1EA0) & 511; fprintf(f, "\nVP start %u in 0x%x out 0x%x\n", st, REG(0x1FF0), REG(0x1FF4));
                    for (uint32_t i = st; i < 512; i++) { vp_insn_t in; vp_decode(rsx_vp[i], &in); vp_disasm(&in, b2, sizeof b2); fprintf(f, "%3u: %s\n", i, b2); if (rsx_vp[i][3] & 1) break; } }
                if (!hlsl_fp(fp_prog, nfp, ctl, dims, src, 1 << 20, &nc)) fprintf(f, "\n%s\n", src);
                fclose(f);
            }
            free(src);
        }
    }
    ID3D11PixelShader *ps = get_ps(fp_addr, fp_prog, nfp, ctl, dims, &nconst);
    if (watch_hit && ps && getenv("MNR_D3D_WATCHOUT")) {   /* debug: the watched draw outputs float3(<MNR_D3D_WATCHOUT>), opaque */
        static struct { uint64_t fp; ID3D11PixelShader *ps; } wv[4096]; static int nwv;   /* keyed by the program without its constants (programs move and addresses get reused) */
        uint64_t wkey = (uint64_t)nfp; for (int i = 0; i < nfp; i++) wkey = rsxc_fnv(&fp_prog[i], offsetof(fp_insn_t, constant), wkey);
        ID3D11PixelShader *v = NULL;
        for (int i = 0; i < nwv; i++) if (wv[i].fp == wkey) v = wv[i].ps;
        if (!v && nwv < 4096) {
            char *src = malloc(1 << 20); int nc = 0; char *tail = src ? NULL : NULL;
            if (src && !hlsl_fp(fp_prog, nfp, ctl, dims, src, (1 << 20) - 4096, &nc)) {
                const char *ret = "  return finish(R[0], R[1], R[2], R[3], R[4], H[0], H[4], H[6], H[8]);\n}\n";
                size_t rl = strlen(ret), sl = strlen(src);
                if (sl > rl && !strcmp(src + sl - rl, ret)) {
                    tail = src + sl - rl;
                    const char *at = getenv("MNR_D3D_WATCHOUT_AT");   /* output at instruction <n> (before it runs) instead of at the end */
                    if (at) { char *q = src; for (int k = 0, want = atoi(at); q && k <= want; k++) {   /* instruction starts, not their saturate/clamp lines */
                                  do q = strstr(q + 1, "\n  t = "); while (q && (!strncmp(q + 7, "saturate(t)", 11) || !strncmp(q + 7, "clamp(t,", 8))); }
                              if (q) tail = q + 1; }
                    sprintf(tail, "  PO o; o.c0 = float4(%s, 1); o.c1 = o.c2 = o.c3 = 0; return o;\n}\n", getenv("MNR_D3D_WATCHOUT"));
                    size_t len; void *code = compile(src, "ps_5_0", &len);
                    if (code) { ID3D11Device_CreatePixelShader(dev, code, len, NULL, &v); free(code); }
                    printf("[watch] variant for FP 0x%x: %s\n", REG(0x08E4), v ? "ok" : "compile failed");
                }
            }
            free(src);
            wv[nwv].fp = wkey; wv[nwv].ps = v; nwv++;
        }
        if (v) ps = v;
    }
    if (!vs || !ps) { if (rsxc_sh_skip) { InterlockedIncrement(&rsx_gpu_sh_skipped); return 1; }
        if (!vs) rsx_gpu_skip_vs++; else rsx_gpu_skip_ps++; droplog(!vs ? "no VS" : "no PS", prim, nelems, 0); return 1; }

    /* elements -> list; index range for vertex upload */
    int tp; uint32_t count, lo = 0xFFFFFFFF, hi = 0; const uint32_t *tri_idx = NULL;
    uint64_t ikey = elems ? 0 : rsx_ix_key(prim); rsxc_ix_t *ix = ikey ? rsxc_ix_slot(ikey) : NULL;
    int ixhit = ix && ix->key == ikey && ix->pos == ebuf_lap;   /* (the ring's contents go when it wraps) */
    if (ixhit) { count = ix->count; lo = ix->lo; hi = ix->hi; tp = ix->tp; ixs_hit++; }
    else { if (ix) { ixs_miss++; elems = rsx_ix_elems(); } else ixs_read++; count = rsxc_to_list(prim, elems, nelems, &tp); tri_idx = rsxc_idx; rsxc_idx_range(tri_idx, count, &lo, &hi); }
    D3D11_PRIMITIVE_TOPOLOGY topo = topo_d3d[tp];
    if (!count) { droplog("no elements", prim, nelems, 0); return 1; }
    if (hi - lo > 4u << 20) { droplog("index range", prim, nelems, hi - lo); return 1; }

    draw_cb_t dc; rsxc_vtx_t vl;
    rsxc_vertex_layout(lo, hi, &dc, &vl);   /* attribute formats and the guest spans to stage (rsx_gpu_common.c) */
    rsxc_span_t *span = vl.span, *grp = vl.grp; int ngrp = vl.ngrp, *gidx = vl.gidx; uint32_t total = vl.total;
    /* vertex data rendered on the GPU (the terrain's positions are drawn into a half-float target and then used as
     * a vertex buffer): bring such render targets back to guest memory before reading them */
    int wrote_back = 0;
    {   surf_t *dl[NSURF]; int nd = 0;   /* (only the GPU-dirty surfaces, not all of them per attribute) */
        nd = surf_dirty_list(dl);
        for (int i = 0; i < nd; i++) {   /* (against the merged runs of memory, which are few, not all 16 attributes) */
            surf_t *o = dl[i]; uint32_t a0 = o->addr, a1 = a0 + surf_dirty_bytes(o);
            for (int k = 0; k < ngrp; k++)
                if (a0 < grp[k].addr + grp[k].size && grp[k].addr < a1 && o->gpu_dirty) { wb_why = 8; surf_writeback(o); wrote_back = 1; break; }
        }
    }
    { rsx_gpu_vbytes += total; for (int k = 0; k < ngrp; k++) if (grp[k].size >= 16384) rsx_gpu_vbig += grp[k].size; }
    { static int n; if (ENVFLAG("MNR_D3D_VTXLOG") && n < 6) for (int a = 0; a < 16; a++)
        if (span[a].size && span[a].addr >= 0xc0000000u && span[a].addr < 0xc0100000u) { n++;
            printf("[d3d] attr %d from 0x%08x (%u bytes):", a, span[a].addr, span[a].size);
            uint32_t nz = 0; for (uint32_t k = 0; k < span[a].size; k++) nz += *gp(span[a].addr + k) != 0;
            printf(" nonzero %u:", nz); for (int k = 0; k < 16; k++) printf(" %04x", ld_u16(span[a].addr + 2 * k));
            printf("\n"); break; } }
    if (zql && rsxc_zq_running) { static int n; if (n++ < 20) {   /* the counted draw's positions (attribute 0) */
        uint32_t f = REG(0x1740), stride = f >> 8 & 0xFF;
        printf("[zq]   attr0 fmt 0x%08x at 0x%08x:", f, span[0].addr);
        for (uint32_t v = lo; v <= hi && v < lo + 4; v++) { printf(" ("); for (int k = 0; k < 4; k++) printf("%g ", u2f(ld_u32(span[0].addr + (v - lo) * stride + 4 * k))); printf(")"); }
        printf("  VP c[0..3] row0 (%g %g %g %g)\n", u2f(rsx_vpc[0][0]), u2f(rsx_vpc[0][1]), u2f(rsx_vpc[0][2]), u2f(rsx_vpc[0][3])); } }
    ensure_vbuf(total + 16); if (!vbuf) return 1;
    {   /* MNR_VSTAT=1 (debug): per 300 flips, vertex bytes copied: all, from RSX local memory, unchanged for 2+ scans */
        static int on = -1; if (on < 0) on = getenv("MNR_VSTAT") != NULL;
        if (on) {
            static double all, loc, stable, stable_loc; static long f0 = -1, draws;
            uint64_t old = rsx_ww_gen_after(rsx_ww_scans() - 4); draws++;
            for (int k = 0; k < ngrp; k++) { int l = grp[k].addr >= 0xC0000000u, st = old != UINT64_MAX && rsx_range_gen(grp[k].addr, grp[k].size) < old;
                all += grp[k].size; if (l) loc += grp[k].size; if (st) stable += grp[k].size; if (st && l) stable_loc += grp[k].size; }
            if (f0 < 0) f0 = rsx_flips;
            if (rsx_flips - f0 >= 300) { double n = (double)(rsx_flips - f0);
                printf("[vstat] per frame: %ld draws, %.1f MB vertex data, %.1f MB from local memory, %.1f MB unchanged 2+ scans (%.1f MB of it local)\n",
                       (long)(draws / n), all / n / 1e6, loc / n / 1e6, stable / n / 1e6, stable_loc / n / 1e6);
                printf("[vstat]   copied %.2f MB a frame (not cached %.2f, ring wrapped %.2f, changed %.2f, changed lately %.2f), %.1f wraps; %.1f MB from the mirror, %.2f MB of pages updated, %.2f MB still being read; by 32 MB of video memory:", vst_put / n / 1e6, vst_why[0] / n / 1e6, vst_why[1] / n / 1e6, vst_why[2] / n / 1e6, vst_why[3] / n / 1e6, (double)(vb_abs - vst_abs) / vb_rsize, vst_mir / n / 1e6, vst_mirput / n / 1e6, vst_busy / n / 1e6);
                for (int i = 0; i < 16; i++) printf(" %.1f", vst_bin[i] / n / 1e6); printf("\n"); memset(vst_bin, 0, sizeof vst_bin); vst_busy = 0;
                vst_put = vst_mir = vst_mirput = 0; memset(vst_why, 0, sizeof vst_why); vst_abs = vb_abs;
                printf("[vstat]   waited for the card %.2f times, %.2f ms a frame\n", vst_nwait / n, vst_wait * 1e3 / n); vst_nwait = 0; vst_wait = 0;
                all = loc = stable = stable_loc = 0; draws = 0; f0 = rsx_flips; }
        }
    }
    /* Vertex cache: a run of guest memory already in the ring from an earlier draw is used from there while write-watch
     * shows no write to it since that upload and none in the last scans before it (a race copied ~35 MB a frame, ~30 MB
     * of it unchanged track and scenery). Entries die when the ring wraps (its contents are discarded) and are not used
     * by a draw that just wrote a GPU surface back into its memory. The rest is copied straight from guest memory into
     * the ring (a staging copy first doubled the copying). MNR_NO_VCACHE=1: copy everything (A/B tests). */
    uint32_t gabs[16], gnew[16], newtotal = 0; uint64_t gg[16], gs[16]; int need[16];
    {   static int off = -1, main_off; if (off < 0) { const char *e = getenv("MNR_NO_VCACHE"); off = e && *e != '2'; main_off = e != NULL; }   /* =2: only for main memory */
        uint64_t old = off || wrote_back ? UINT64_MAX : rsx_ww_gen_after(rsx_ww_scans() - 3);
        uint8_t *m = NULL; uint32_t ahead = vb_ahead();
        for (int k = 0; k < ngrp; k++) {
            need[k] = 1; gg[k] = UINT64_MAX;
            int local = grp[k].addr >= 0xC0000000u; if (local) vst_bin[(grp[k].addr - 0xC0000000u) >> 25 & 15] += grp[k].size;
            if (old != UINT64_MAX && grp[k].size && (local || (grp[k].size >= 1024 && !main_off))) {   /* (small runs in main memory: copied) */
                uint64_t g = rsx_range_gen_vtx(grp[k].addr, grp[k].size, &gs[k]);
                if (g < old && local && vb_mirror && rsx_vm_on && grp[k].addr >= VB_BASE && (uint64_t)grp[k].addr + grp[k].size <= (uint64_t)VB_BASE + VB_LOCAL) {
                    int64_t o = vb_from_mirror(grp[k].addr, grp[k].size, &m);
                    if (o >= 0) { gabs[k] = (uint32_t)o; need[k] = 0; continue; }
                }
                vc_t *e = &vcache[vc_slot(grp[k].addr, grp[k].size)];
                int same = e->addr == grp[k].addr && e->size == grp[k].size, kept = same && e->at + vb_rsize >= vb_claim + 2ull * total + VB_SEG + ahead;   /* (nor overwritten by what this draw adds) */
                if (kept && e->gen == g && e->sample == gs[k] && g < old) { gabs[k] = vb_off(e->at); vb_use(e->at, grp[k].size); need[k] = 0; }
                else vst_why[!same ? 0 : !kept ? 1 : e->gen != g || e->sample != gs[k] ? 2 : 3] += grp[k].size;
                gg[k] = g;
            }
            if (need[k]) { gnew[k] = newtotal; newtotal += (grp[k].size + 3) & ~3u; }
        }
        vst_put += newtotal;
        if (newtotal) {
            uint64_t at = vb_alloc(newtotal + 4);
            if (!m) { D3D11_MAPPED_SUBRESOURCE r; if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)vbuf, 0, D3D11_MAP_WRITE_NO_OVERWRITE, 0, &r))) m = r.pData; }
            for (int k = 0; k < ngrp; k++) if (need[k]) {
                if (!m) { gabs[k] = 0; continue; }
                gabs[k] = vb_off(at + gnew[k]); memcpy(m + gabs[k], gp(grp[k].addr), grp[k].size);
                if (gg[k] != UINT64_MAX) { vc_t *e = &vcache[vc_slot(grp[k].addr, grp[k].size)]; e->addr = grp[k].addr; e->size = grp[k].size; e->gen = gg[k]; e->sample = gs[k]; e->at = at + gnew[k]; }
            }
            vb_use(at, newtotal + 4);
        }
        if (m) ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)vbuf, 0);
    }
    for (int a = 0; a < 16; a++) if (dc.afmt[a][3]) dc.abase[a][0] += (int32_t)(gabs[gidx[a]] - grp[gidx[a]].off);
    uint32_t eoff;
    if (ixhit) eoff = (uint32_t)ix->off;
    else {
        ensure_ebuf(count);
        uint32_t was = ebuf_pos; eoff = ring_put(ebuf, &ebuf_pos, ebuf_size, tri_idx, count * 4, 4); if (ebuf_pos <= was) ebuf_lap++;
        if (ix) *ix = (rsxc_ix_t){ikey, ebuf_lap, eoff, count, lo, hi, tp};
    }
    { static int on = -1; static long f0; if (on < 0) on = getenv("MNR_VSTAT") != NULL; if (on && rsx_flips - f0 >= 300) { double n = (double)(rsx_flips - f0); f0 = rsx_flips;
        printf("[ixcache] per frame: %.0f draws reused their indices, %.0f sent, %.0f not one run; %llu laps\n", ixs_hit / n, ixs_miss / n, ixs_read / n, (unsigned long long)ebuf_lap); ixs_hit = ixs_miss = ixs_read = 0; } }

    for (int k = 0; k < 4; k++) {
        dc.vscale[k] = u2f(REG(0x0A30 + 4 * k)) * (k == 0 ? rt.aax : k == 1 ? rt.aay : 1);
        dc.voff[k] = u2f(REG(0x0A20 + 4 * k)) * (k == 0 ? rt.aax : k == 1 ? rt.aay : 1);
    }
    {   /* MNR_ASPECT: menus and HUD stay 16:9, in the middle, clipped to it (rsx_gpu_common.c) */
        float uix = rt.sx != rt.sy ? rsxc_ui_xscale(REG(0x1EA0) & 511, rt.sx, rt.sy) : 1.0f;
        if (uix != 1.0f) {
            dc.vscale[0] *= uix;
            D3D11_RECT r = bound_sc; int x0 = (int)r.left, x1 = (int)r.right;
            rsxc_ui_clip(uix, rt.w * rt.sx, &x0, &x1); r.left = x0; r.right = x1;
            if (memcmp(&r, &bound_sc, sizeof r)) { ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &r); bound_sc = r; }   /* (the next draw sets its own) */
        }
        float uiy = rt.sx != rt.sy ? rsxc_ui_yscale(REG(0x1EA0) & 511, rt.sx, rt.sy) : 1.0f;
        if (uiy != 1.0f) {
            dc.vscale[1] *= uiy;
            D3D11_RECT r = bound_sc; int y0 = (int)r.top, y1 = (int)r.bottom;
            rsxc_ui_clip(uiy, rt.h * rt.sy, &y0, &y1); r.top = y0; r.bottom = y1;
            if (memcmp(&r, &bound_sc, sizeof r)) { ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &r); bound_sc = r; }
        }
    }
    dc.surf[0] = (float)rt.w; dc.surf[1] = (float)rt.h;
    {   if (tgtlog_match(&rt))
            printf("[tgtlog] flip %ld draw into 0x%08x (%ux%u, rt %ux%u): %u verts, FP 0x%x, viewport scale (%g %g) offset (%g %g), clip x %d-%d y %d-%d, window 0x%x\n",
                   rsx_flips, rt.color[0]->addr, rt.color[0]->w, rt.color[0]->h, rt.w, rt.h, count, REG(0x08E4), dc.vscale[0], dc.vscale[1], dc.voff[0], dc.voff[1],
                   rt.clip_x0, rt.clip_x1, rt.clip_y0, rt.clip_y1, REG(0x02B8));
    }
    upload(cb_draw, &dc, sizeof dc);
    static uint32_t last_vpc_gen = 0xFFFFFFFF;
    if (rsx_vpc_gen != last_vpc_gen) { upload(cb_vpc, rsx_vpc, sizeof(uint32_t) * 468 * 4); last_vpc_gen = rsx_vpc_gen; }

    /* fragment constants and textures */
    static float fc[FP_MAX_INSNS][4];
    int ci = 0;
    for (int i = 0; i < nfp; i++) if (fp_prog[i].has_const) memcpy(fc[ci++], fp_prog[i].constant, 16);
    {   /* (unchanged since the last draw: the buffer still holds them) */
        static float last[FP_MAX_INSNS][4]; static int nlast = -1;
        if (ci != nlast || memcmp(last, fc, 16 * (size_t)ci)) { upload(cb_fpc, fc, 16 * (ci ? ci : 1)); memcpy(last, fc, 16 * (size_t)ci); nlast = ci; }
    }
    fpd_cb_t fd; memset(&fd, 0, sizeof fd);
    ID3D11ShaderResourceView *srv[16] = {0}; ID3D11SamplerState *smp[16] = {0};
    uint32_t fp_tex_used = rsxc_fp_tex_used(fp_prog, nfp);   /* only the units the program samples (rsx_gpu_common.c) */
    for (int u = 0; u < 16; u++) {
        if (!ten[u] || !(fp_tex_used >> u & 1)) continue;
        uint32_t is_surf, is_depth;
        srv[u] = tex_srv(u, &ti[u], &is_surf, &is_depth);
        {   /* MNR_D3D_TGTLOG=<hex addr> (debug): the textures each draw into that colour target samples */
            if (tgtlog_match(&rt)) {
                surf_t *ss = is_surf ? surf_find(ti[u].addr, is_depth) : NULL;
                printf("[tgtlog] flip %ld unit %d tex 0x%08x %ux%u fmt 0x%02x linear %u pitch %u%s", rsx_flips, u, ti[u].addr, ti[u].w, ti[u].h, ti[u].fmt, ti[u].linear, ti[u].pitch, is_surf ? " SURFACE" : " (from memory)");
                if (ss) printf(" (surface %ux%u pitch %u drawn_at %llu)", ss->w, ss->h, ss->pitch, (unsigned long long)ss->drawn_at);
                printf("\n");
            }
        }
        {   /* MNR_D3D_TEXSET=<from flip>: per frame, the distinct textures (address, size, format, surface?) sampled by draws into
             * the main scene target (debug: what lighting inputs a frame uses) */
            static long from = -2; if (from == -2) { const char *e = getenv("MNR_D3D_TEXSET"); from = e ? atol(e) : -1; }
            if (from >= 0 && rsx_flips >= from && rt.ncolor && rt.color[0]->w == 2560) {
                static uint32_t seen[256]; static int nseen; static long sf = -1;
                if (sf != rsx_flips) { sf = rsx_flips; nseen = 0; }
                int dup = 0; for (int k = 0; k < nseen; k++) if (seen[k] == ti[u].addr) dup = 1;
                if (!dup && nseen < 256) { seen[nseen++] = ti[u].addr;
                    printf("[texset] flip %ld unit %d tex 0x%08x %ux%u fmt 0x%02x%s FP 0x%x depth 0x%x\n", rsx_flips, u, ti[u].addr, ti[u].w, ti[u].h, ti[u].fmt, is_surf ? " (surface)" : "",
                           REG(0x08E4), rt.depth ? rt.depth->addr : 0); }
            }
        }
        smp[u] = (dims[u] & 0x80) ? (ID3D11SamplerState *)shadow_sampler(&ti[u], REG(0x1A08 + 0x20 * u) >> 28) : sampler(&ti[u]);
        fd.remap[u][0] = ti[u].remap & 0xFF; fd.remap[u][1] = (ti[u].remap >> 8) & 0xFF;
        fd.remap[u][2] = is_surf && !is_depth;
        if (fd.remap[u][2]) { surf_t *cs = surf_find(ti[u].addr, 0); if (cs && cs->rsx_fmt == 9) fd.remap[u][2] = 2; }   /* B8 target: broadcast */
        fd.remap[u][3] = is_depth ? (ti[u].fmt == 0x85 ? 2 : 1) : 0;   /* 2: depth bytes as ARGB8 */
        /* coordinate scale: unnormalized (texel) coordinates, and surfaces whose D3D texture differs in size */
        float sx = ti[u].unnorm ? 1.0f / ti[u].w : 1.0f, sy = ti[u].unnorm ? 1.0f / ti[u].h : 1.0f;
        if (is_surf) {
            surf_t *s = surf_find(ti[u].addr, is_depth);
            if (s) {
                uint32_t ew = ti[u].w * s->aa_x <= s->w ? ti[u].w * s->aa_x : ti[u].w, eh = ti[u].h * s->aa_y <= s->h ? ti[u].h * s->aa_y : ti[u].h;
                sx *= (float)ew / s->w; sy *= (float)eh / s->h;
            }
        }
        fd.tex_size[u][0] = sx; fd.tex_size[u][1] = sy;
    }
    fd.wps[0] = 1.0f / rt.sx; fd.wps[1] = 1.0f / rt.sy;   /* (used only by programs built with res_scale) */
    fd.alpha_ref[0] = (REG(0x030C) & 0xFF) / 255.0f;
    fd.alpha_func[0] = REG(0x0308) & 0xF; fd.alpha_func[1] = REG(0x0304) & 1;
    { static int flat = -1; if (flat < 0) flat = getenv("MNR_D3D_FLAT") != NULL; fd.alpha_func[2] = flat && (REG(0x0A74) & 1); static uint32_t dn; if (flat) fd.alpha_func[3] = ++dn % 997; }   /* debug: a colour per 3D draw */
    { static fpd_cb_t last; static int have; if (!have || memcmp(&last, &fd, sizeof fd)) { upload(cb_fpd, &fd, sizeof fd); last = fd; have = 1; } }

    apply_states(rt.ncolor, rt.ncolor ? rt.color[0]->rsx_fmt : 0);
    {   /* only what changed since the last draw (thousands of draws a frame; the driver checks every call) */
        static D3D11_PRIMITIVE_TOPOLOGY c_topo; static ID3D11VertexShader *c_vs; static ID3D11PixelShader *c_ps;
        static ID3D11ShaderResourceView *c_vsr, *c_srv[16]; static ID3D11SamplerState *c_smp[16];
        static int off = -1; if (off < 0) off = getenv("MNR_D3D_NO_STATE_CACHE") != NULL;
        if (!ds_valid || off) {
            ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
            ID3D11DeviceContext_IASetIndexBuffer(ctx, ebuf, DXGI_FORMAT_R32_UINT, 0);
            ID3D11Buffer *vcb[2] = {cb_vpc, cb_draw}, *pcb[2] = {cb_fpc, cb_fpd};
            ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 2, vcb);
            ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 2, pcb);
            c_topo = (D3D11_PRIMITIVE_TOPOLOGY)-1; c_vs = NULL; c_ps = NULL;
            c_vsr = (ID3D11ShaderResourceView *)-1; memset(c_srv, 0xFF, sizeof c_srv); memset(c_smp, 0xFF, sizeof c_smp);
            ds_valid = 1;
        }
        if (topo != c_topo) { ID3D11DeviceContext_IASetPrimitiveTopology(ctx, topo); c_topo = topo; }
        if (vs != c_vs) { ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0); c_vs = vs; }
        if (ps != c_ps) { ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0); c_ps = ps; }
        if (vbuf_srv != c_vsr) { ID3D11DeviceContext_VSSetShaderResources(ctx, 0, 1, &vbuf_srv); c_vsr = vbuf_srv; }
        int lo_s = 16, hi_s = -1, lo_m = 16, hi_m = -1;
        for (int u = 0; u < 16; u++) {
            if (srv[u] != c_srv[u]) { if (u < lo_s) lo_s = u; hi_s = u; }
            if (smp[u] != c_smp[u]) { if (u < lo_m) lo_m = u; hi_m = u; }
        }
        if (hi_s >= 0) { ID3D11DeviceContext_PSSetShaderResources(ctx, lo_s, hi_s - lo_s + 1, srv + lo_s); memcpy(c_srv + lo_s, srv + lo_s, (hi_s - lo_s + 1) * sizeof *srv); }
        if (hi_m >= 0) { ID3D11DeviceContext_PSSetSamplers(ctx, lo_m, hi_m - lo_m + 1, smp + lo_m); memcpy(c_smp + lo_m, smp + lo_m, (hi_m - lo_m + 1) * sizeof *smp); }
        if (off) ds_valid = 0;
    }
    if (zql && rsxc_zq_running) { static int n; if (n++ < 40) printf("[zq]   -> drawn: %u vertices, alpha test %u (func 0x%x ref 0x%x), FP 0x%x\n", count, REG(0x0304) & 1, REG(0x0308), REG(0x030C), REG(0x08E4)); }
    {   /* MNR_GPU_REPEAT=<n> (debug): every draw n more times, so the graphics card is what limits the speed */
        static int rep = -1; if (rep < 0) { const char *e = getenv("MNR_GPU_REPEAT"); rep = e ? atoi(e) : 0; }
        for (int i = 0; i < rep; i++) ID3D11DeviceContext_DrawIndexed(ctx, count, eoff / 4, 0);
    }
    ID3D11DeviceContext_DrawIndexed(ctx, count, eoff / 4, 0);   /* (indexed: a vertex shared by several triangles is computed once) */
    if (watch_hit && getenv("MNR_D3D_WATCHSAVE") && rt.ncolor) {   /* debug: the target after the watched draw, every 30th flip */
        static long last = -100; static int ns;
        if (rsx_flips - last >= 30 && ns < 30) { char nm[64]; snprintf(nm, sizeof nm, "watch_%05ld.bmp", rsx_flips); save_surface_bmp(rt.color[0], nm); last = rsx_flips; ns++;
            const char *e = getenv("MNR_D3D_WATCHSTEP"); if (e && ns == atoi(e)) stepdump_force = rsx_flips + 1; }   /* step-dump the frame after the <n>th save */
    }
    {   /* MNR_D3D_STEPDUMP=<flip>: the main scene buffer after every 40th draw into it during that frame */
        {   /* MNR_D3D_CONSTLOG=<from flip>,<tex0 hex>: all vertex constants at the first main-pass draw with that texture, each flip (debug) */
            static long from = -2; static uint32_t tex; static long last = -1;
            if (from == -2) { const char *e = getenv("MNR_D3D_CONSTLOG"); from = e ? atol(e) : -1; tex = e && strchr(e, ',') ? (uint32_t)strtoul(strchr(e, ',') + 1, NULL, 16) : 0; }
            if (from >= 0 && rsx_flips >= from && rsx_flips < from + 400 && last != rsx_flips && (!tex || (ten[0] && ti[0].addr == tex)) && rt.ncolor && rt.color[0]->w >= 2560) {
                last = rsx_flips; printf("[const] flip %ld", rsx_flips);
                for (int ci = 0; ci < 468; ci++) { float f4[4]; memcpy(f4, rsx_vpc[ci], 16); printf(" %g,%g,%g,%g", f4[0], f4[1], f4[2], f4[3]); }
                printf("\n");
            }
        }
        static long sf = -2; static int n;
        if (sf == -2) { const char *e = getenv("MNR_D3D_STEPDUMP"); sf = e ? atol(e) : -1; }
        if (stepdump_force >= 0) { sf = stepdump_force; stepdump_force = -1; n = 0; }
        static int every = -1; if (every < 0) { const char *e = getenv("MNR_D3D_STEPEVERY"); every = e ? atoi(e) : 40; if (every < 1) every = 1; }
        static long long stt = -2; if (stt == -2) { const char *e = getenv("MNR_D3D_STEPTARGET"); stt = e ? (long long)strtoull(e, NULL, 16) : -1; }   /* only draws into that colour offset */
        if (stt >= 0 && REG(0x0210) == (uint32_t)stt && sf >= 0 && rsx_flips >= sf - 2 && rsx_flips <= sf) { static long lastp = -1; if (lastp != rsx_flips) { lastp = rsx_flips; printf("[step] flip %ld draws into target (%u x %u, ncolor %d)\n", rsx_flips, rt.color[0] ? rt.color[0]->w : 0, rt.color[0] ? rt.color[0]->h : 0, rt.ncolor); } }
        if (stt >= 0 && sf >= 0 && rsx_flips > sf && REG(0x0210) == (uint32_t)stt && !n) sf = rsx_flips;   /* the first frame from <flip> on that draws into it */
        if (sf >= 0 && rsx_flips == sf && rt.ncolor && rt.color[0]->w >= 1024 && rt.color[0]->h >= 600 && (stt < 0 || REG(0x0210) == (uint32_t)stt)) {
            static int logall = -1; if (logall < 0) logall = getenv("MNR_D3D_STEPLOGALL") != NULL;   /* log every draw, save every <every>th */
            if (logall) {   /* and each program once: disassembly and texture units to stepfp_<FP>.txt */
                static uint32_t seen[4096]; static int nseen; int known = 0;
                for (int i = 0; i < nseen; i++) if (seen[i] == REG(0x08E4)) known = 1;
                if (!known && nseen < 4096) {
                    seen[nseen++] = REG(0x08E4); char nm[64]; snprintf(nm, sizeof nm, "stepfp_%x.txt", REG(0x08E4)); FILE *f = fopen(nm, "w");
                    if (f) { for (int u = 0; u < 16; u++) if (ten[u]) fprintf(f, "tex%d addr 0x%08x %ux%u fmt 0x%x dims %u remap 0x%x%s%s\n", u, ti[u].addr, ti[u].w, ti[u].h, ti[u].fmt, dims[u], ti[u].remap,
                                                                         surf_find(ti[u].addr, 0) ? " [colour surface]" : "", surf_find(ti[u].addr, 1) ? " [depth surface]" : "");
                             char b2[512]; for (int i = 0; i < nfp; i++) { fp_disasm(&fp_prog[i], b2, sizeof b2); fprintf(f, "%3d: %s\n", i, b2); } fclose(f); }
                }
            }
            int white = -1;
            if (logall && getenv("MNR_D3D_STEPWHITE") && rt.color[0]->dxfmt == DXGI_FORMAT_R8G8B8A8_UNORM) {   /* near-white pixels in the upper middle band after each draw */
                static ID3D11Texture2D *stg; static UINT sw, sh;
                D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(rt.color[0]->tex, &d);
                if (!stg || sw != d.Width || sh != d.Height) { if (stg) ID3D11Texture2D_Release(stg); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
                    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &stg))) stg = NULL; sw = d.Width; sh = d.Height; }
                D3D11_MAPPED_SUBRESOURCE m;
                if (stg) { ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)stg, (ID3D11Resource *)rt.color[0]->tex);
                    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &m))) { white = 0;
                        for (UINT y = sh / 4; y < sh * 55 / 100; y += 2) { const uint8_t *row = (const uint8_t *)m.pData + y * m.RowPitch;
                            for (UINT x = 0; x < sw; x += 2) if (row[4 * x] > 225 && row[4 * x + 1] > 225 && row[4 * x + 2] > 225) white++; }
                        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stg, 0); } }
            }
            if (logall && (n % every || white >= 0)) printf("[step] %04d FP 0x%x tex0 0x%08x %ux%u fmt 0x%x | blend %u 0x%08x 0x%08x | count %u | depth %u write %u func 0x%x | cm 0x%08x | st %u f 0x%x ref 0x%x m 0x%x wm 0x%x | nfp %d white %d\n", n, REG(0x08E4), ten[0] ? ti[0].addr : 0, ten[0] ? ti[0].w : 0, ten[0] ? ti[0].h : 0, ten[0] ? ti[0].fmt : 0,
                                            REG(0x0310) & 1, REG(0x0314), REG(0x0318), count, REG(0x0A74) & 1, REG(0x0A70) & 1, REG(0x0A6C), REG(0x0324),
                                            REG(0x0328) & 1, REG(0x0330), REG(0x0334), REG(0x0338), REG(0x032C), nfp, white);
            if (n % every == 0) { char nm[64]; snprintf(nm, sizeof nm, "step_%04d.bmp", n); save_surface_bmp(rt.color[0], nm);
                printf("[step] %04d FP 0x%x tex0 0x%08x %ux%u fmt 0x%x | blend %u 0x%08x 0x%08x eq 0x%08x | colormask 0x%08x | alphatest %u | count %u | depth %u func 0x%x write %u | stencil %u func 0x%x ref 0x%x mask 0x%x wmask 0x%x ops 0x%x/0x%x/0x%x | Z 0x%x zfmt %u\n", n, REG(0x08E4),
                       ten[0] ? ti[0].addr : 0, ten[0] ? ti[0].w : 0, ten[0] ? ti[0].h : 0, ten[0] ? ti[0].fmt : 0, REG(0x0310) & 1, REG(0x0314), REG(0x0318), REG(0x0320), REG(0x0324), REG(0x0304) & 1, count,
                       REG(0x0A74) & 1, REG(0x0A6C), REG(0x0A70) & 1, REG(0x0328) & 1, REG(0x0330), REG(0x0334), REG(0x0338), REG(0x032C), REG(0x033C), REG(0x0340), REG(0x0344),
                       REG(0x0214), (REG(0x0208) >> 5) & 7);
                for (int ci = 256; ci < 268; ci++) { float f4[4]; memcpy(f4, rsx_vpc[ci], 16); printf("   c%d=(%g %g %g %g)", ci, f4[0], f4[1], f4[2], f4[3]); }
                printf("\n"); }
            n++;
        }
    }
    {   /* MNR_D3D_SAVETARGET=<hex colour offset>: after each draw into that target, save it and the surface
         * bound as texture 0 (if it is a render target) as BMPs (debug) */
        static long st = -2; static int n;
        if (st == -2) { const char *e = getenv("MNR_D3D_SAVETARGET"); st = e ? (long)strtoul(e, NULL, 16) : -1; }
        static int sw_ = -2, sh_; if (sw_ == -2) { const char *e = getenv("MNR_D3D_SAVE_WH"); sw_ = -1; if (e) sscanf(e, "%dx%d", &sw_, &sh_); }   /* or every target of that size */
        int skipfp = 0;   /* MNR_D3D_SAVE_SKIPFP=<hex>,<hex>: not draws with these FP register values (e.g. hundreds of brush stamps) */
        { const char *e = ENVSTR("MNR_D3D_SAVE_SKIPFP"); if (e) { char want[16]; snprintf(want, sizeof want, "%x", REG(0x08E4)); if (strstr(e, want)) skipfp = 1; } }
        static int sfmt = -2; if (sfmt == -2) { const char *e = getenv("MNR_D3D_SAVE_FMT"); sfmt = e ? atoi(e) : -1; }   /* or every target of that RSX colour format */
        static int smax = -1; if (smax < 0) { const char *e = getenv("MNR_D3D_SAVE_MAX"); smax = e ? atoi(e) : 200; }
        static long sfrom = -1; if (sfrom < 0) { const char *e = getenv("MNR_D3D_SAVE_FROM"); sfrom = e ? atol(e) : 0; }   /* from that flip on */
        if (rsx_flips < sfrom) skipfp = 1;
        { const char *e = ENVSTR("MNR_D3D_SAVE_SKIPADDR"); char want[16]; if (e && rt.ncolor) { snprintf(want, sizeof want, "%08x", rt.color[0]->addr); if (strstr(e, want)) skipfp = 1; } }
        if (!skipfp && ((st >= 0 && REG(0x0210) == (uint32_t)st) || (sw_ > 0 && rt.ncolor && (int)rt.color[0]->w == sw_ && (int)rt.color[0]->h == sh_)
                        || (sfmt >= 0 && rt.ncolor && (int)rt.color[0]->rsx_fmt == sfmt)) && rt.ncolor && n < smax) {
            char nm[64]; snprintf(nm, sizeof nm, "tgt_%03d_f%ld_%08x.bmp", n, rsx_flips, rt.color[0]->addr); save_surface_bmp(rt.color[0], nm);
            printf("[savetarget] %03d flip %ld target 0x%08x fmt %u FP 0x%x tex0 0x%08x fmt 0x%x tex1 0x%08x blend %u colormask 0x%08x\n", n, rsx_flips, rt.color[0]->addr, rt.color[0]->rsx_fmt, REG(0x08E4),
                   ten[0] ? ti[0].addr : 0, ten[0] ? ti[0].fmt : 0, ten[1] ? ti[1].addr : 0, REG(0x0310) & 1, REG(0x0324));
            if (getenv("MNR_D3D_SAVE_CONSTS")) {   /* the program's inline constants, as this draw used them (debug) */
                printf("[savetarget] %03d blend sf 0x%08x df 0x%08x eq 0x%08x color 0x%08x consts", n, REG(0x0314), REG(0x0318), REG(0x0320), REG(0x031C));
                for (int i = 0; i < nfp; i++) if (fp_prog[i].has_const) printf(" {%g,%g,%g,%g}", fp_prog[i].constant[0], fp_prog[i].constant[1], fp_prog[i].constant[2], fp_prog[i].constant[3]);
                printf("\n");
                char want[16]; snprintf(want, sizeof want, ",%d,", n); const char *e = ENVSTR("MNR_D3D_SAVE_TEX");   /* ",89,183,": these steps' textures (debug) */
                if (e && strstr(e, want)) for (int u = 0; u < 4; u++) if (ten[u] && ti[u].w <= 1024 && ti[u].h <= 1024 && !ti[u].is_float) {
                    uint8_t *px = malloc((size_t)ti[u].w * ti[u].h * 4); if (!px) continue;
                    rsx_tex_decode(u, px);   /* A,R,G,B bytes */
                    for (int half = 0; half < 2; half++) {   /* colour, then alpha as grey */
                        char tn[64]; snprintf(tn, sizeof tn, "tex_%03d_u%d_%s_%08x.bmp", n, u, half ? "alpha" : "rgb", ti[u].addr);
                        FILE *f = fopen(tn, "wb"); if (!f) continue;
                        uint32_t w = ti[u].w, h = ti[u].h, sz = 54 + w * h * 3;
                        uint8_t hd[54] = {'B', 'M'}; memcpy(hd + 2, &sz, 4); hd[10] = 54; hd[14] = 40; memcpy(hd + 18, &w, 4); int32_t nh = -(int32_t)h; memcpy(hd + 22, &nh, 4); hd[26] = 1; hd[28] = 24;
                        fwrite(hd, 1, 54, f);
                        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) { const uint8_t *p = px + 4 * ((size_t)y * w + x);
                            uint8_t bgr[3] = {half ? p[0] : p[3], half ? p[0] : p[2], half ? p[0] : p[1]}; fwrite(bgr, 1, 3, f); }
                        fclose(f);
                    }
                    printf("[savetarget] %03d tex%d 0x%08x %ux%u fmt 0x%x remap 0x%x levels %u\n", n, u, ti[u].addr, ti[u].w, ti[u].h, ti[u].fmt, ti[u].remap, ti[u].levels);
                    free(px);
                }
            }
            if (ten[0]) { surf_t *src = surf_find(ti[0].addr, 0); if (src) { snprintf(nm, sizeof nm, "tgt_%03d_src_%08x.bmp", n, ti[0].addr); save_surface_bmp(src, nm); }
                          else printf("[d3d] savetarget %d: texture 0 at 0x%08x is not a render target\n", n, ti[0].addr); }
            n++;
        }
    }
    return 1;
}

static void clear_channels(surf_t *s, const float col[4], UINT8 wmask, const D3D11_RECT *r);
/* ------------------------------------------------------------------ occlusion (ZPASS pixel count) reports
 * The report bookkeeping (runs of draws, pending reports, late values) is in rsx_gpu_common.c; here the Direct3D
 * occlusion queries it counts with, one pool slot per run of draws. */
#define ZQ_POOL 64
static ID3D11Query *zq_pool[ZQ_POOL];
static int zq_begin(int i) {
    if (!zq_pool[i]) { D3D11_QUERY_DESC qd = {D3D11_QUERY_OCCLUSION, 0}; if (FAILED(ID3D11Device_CreateQuery(dev, &qd, &zq_pool[i]))) return 0; }
    ID3D11DeviceContext_Begin(ctx, (ID3D11Asynchronous *)zq_pool[i]);
    return 1;
}
static void zq_end(int i) { ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)zq_pool[i]); }
static int zq_get(int i, int block, uint64_t *out) {
    UINT64 n = 0;
    if (block) { while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)zq_pool[i], &n, sizeof n, 0) == S_FALSE) ; *out = n; return 1; }
    if (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)zq_pool[i], &n, sizeof n, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return 0;
    *out = n; return 1;
}
static const rsxc_zq_ops_t d3d_zq = {zq_begin, zq_end, zq_get};

int rsx_gpu_clear(uint32_t mask) {
    if (!dev || failed) return 0;
    rt_t rt;
    if (!bind_targets(&rt, (mask & 3) ? 1 : 0)) return 1;   /* a clear writes */
    D3D11_RECT r = {rt.clip_x0, rt.clip_y0, rt.clip_x1, rt.clip_y1};
    int full = rt.clip_x0 <= 0 && rt.clip_y0 <= 0 && (uint32_t)rt.clip_x1 >= rt.w && (uint32_t)rt.clip_y1 >= rt.h;
    if (mask & 0xF0) {
        uint32_t c = REG(0x1D90);
        float col[4] = {((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f};
        /* CLEAR_SURFACE has a bit per channel (0x10 R, 0x20 G, 0x40 B, 0x80 A): the character composite
         * clears only alpha (to make the texture opaque) before copying it out */
        UINT8 wm = (UINT8)((mask & 0x10 ? D3D11_COLOR_WRITE_ENABLE_RED : 0) | (mask & 0x20 ? D3D11_COLOR_WRITE_ENABLE_GREEN : 0) |
                           (mask & 0x40 ? D3D11_COLOR_WRITE_ENABLE_BLUE : 0) | (mask & 0x80 ? D3D11_COLOR_WRITE_ENABLE_ALPHA : 0));
        for (int i = 0; i < rt.ncolor; i++) {
            if (wm != D3D11_COLOR_WRITE_ENABLE_ALL) clear_channels(rt.color[i], col, wm, &r);
            else if (full || !ctx1) ID3D11DeviceContext_ClearRenderTargetView(ctx, rt.color[i]->rtv, col);
            else { D3D11_RECT pr = {(LONG)(r.left * rt.sx), (LONG)(r.top * rt.sy), (LONG)ceilf(r.right * rt.sx), (LONG)ceilf(r.bottom * rt.sy)};
                   ID3D11DeviceContext1_ClearView(ctx1, (ID3D11View *)rt.color[i]->rtv, col, &pr, 1); }
        }
    }
    if ((mask & 3) && rt.depth) {
        uint32_t z = REG(0x1D8C);
        float depth = rt.depth->rsx_fmt == 1 ? (z & 0xFFFF) / 65535.0f : (z >> 8) / 16777215.0f;
        UINT flags = (mask & 1 ? D3D11_CLEAR_DEPTH : 0) | (mask & 2 ? D3D11_CLEAR_STENCIL : 0);
        ID3D11DeviceContext_ClearDepthStencilView(ctx, rt.depth->dsv, flags, depth, (UINT8)(z & 0xFF));
    }
    return 1;
}

/* ------------------------------------------------------------------ presentation */
static ID3D11VertexShader *blit_vs; static ID3D11PixelShader *blit_ps; static ID3D11SamplerState *blit_smp;
static const char blit_vs_src[] =
    "struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "VO main(uint id : SV_VertexID) { VO o; float2 p = float2((id << 1) & 2, id & 2); o.uv = p; o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n";
static const char blit_ps_src[] =
    "Texture2D t : register(t0); SamplerState s : register(s0); cbuffer C : register(b0) { float4 sc; };\n"
    "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target { float4 c = t.Sample(s, uv * sc.xy); return float4(c.rgb, 1); }\n";
static ID3D11Buffer *blit_cb;
/* MNR_FXAA=1: the picture is smoothed on its way to the window (FXAA: edges found by brightness contrast, blended along
 * them; about 0.2 ms at 1080p). sc.zw: the source's texel size. */
static ID3D11PixelShader *fxaa_ps;
static const char fxaa_ps_src[] = UPS_HLSL_FXAA;
/* MNR_UPSCALE=1 (rsxc_upscale): the picture copied at its own size (with FXAA, if on) into up_tex, brightness in alpha,
 * then onto the window with the edge-adaptive upscale (rsx_upscale.h) */
static ID3D11PixelShader *up_pre_ps[2], *up_ps;   /* [1]: with FXAA */
static ID3D11Texture2D *up_tex; static ID3D11RenderTargetView *up_rtv; static ID3D11ShaderResourceView *up_srv; static uint32_t up_w, up_h;
static int fxaa_on(void);
static int up_ready(uint32_t w, uint32_t h) {   /* its shaders and a w x h up_tex; 0: not possible */
    static int bad;
    if (bad) return 0;
    if (!up_ps) {
        size_t len; void *code = compile(UPS_HLSL_PRE, "ps_5_0", &len);
        if (!code || FAILED(ID3D11Device_CreatePixelShader(dev, code, len, NULL, &up_pre_ps[0]))) up_pre_ps[0] = NULL;
        free(code); code = fxaa_on() ? compile(UPS_HLSL_PRE_FXAA, "ps_5_0", &len) : NULL;
        if (fxaa_on() && (!code || FAILED(ID3D11Device_CreatePixelShader(dev, code, len, NULL, &up_pre_ps[1])))) up_pre_ps[1] = NULL;
        free(code); code = compile(UPS_HLSL_UP, "ps_5_0", &len);
        if (!code || FAILED(ID3D11Device_CreatePixelShader(dev, code, len, NULL, &up_ps))) up_ps = NULL;
        free(code);
        if (!up_pre_ps[0] || (fxaa_on() && !up_pre_ps[1]) || !up_ps) { bad = 1; printf("[d3d] the upscale shaders failed: MNR_UPSCALE is ignored\n"); return 0; }
    }
    if (up_tex && up_w == w && up_h == h) return 1;
    if (up_srv) ID3D11ShaderResourceView_Release(up_srv);
    if (up_rtv) ID3D11RenderTargetView_Release(up_rtv);
    if (up_tex) ID3D11Texture2D_Release(up_tex);
    up_tex = NULL; up_rtv = NULL; up_srv = NULL; up_w = w; up_h = h;
    D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &up_tex))) { up_tex = NULL; bad = 1; }
    else if (FAILED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)up_tex, NULL, &up_rtv))) { up_rtv = NULL; bad = 1; }
    else if (FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)up_tex, NULL, &up_srv))) { up_srv = NULL; bad = 1; }
    if (bad) printf("[d3d] no %ux%u texture for the upscale: MNR_UPSCALE is ignored\n", w, h);
    return !bad;
}
/* CPU-drawn images (the loading screens are written straight into the display buffers) into a larger texture: the rows
 * go into a game-size texture, which is drawn stretched with bilinear filtering (nearest made 1.5x uneven and blocky).
 * r.xy keeps the filter inside the uploaded rows (the rest of the game-size texture is stale). */
static ID3D11PixelShader *upsc_ps;
static const char upsc_ps_src[] =
    "Texture2D t : register(t0); SamplerState s : register(s0); cbuffer C : register(b0) { float4 r; };\n"
    "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t.SampleLevel(s, float2(uv.x, clamp(uv.y, r.x, r.y)), 0); }\n";
static int surf_upscale_gpu(surf_t *s, uint32_t y0, uint32_t y1, const void *buf, uint32_t bpp) {
    static struct { ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv; uint32_t w, h; DXGI_FORMAT f; } tmp[4]; static int next;
    if (!s->rtv || !blit_vs || !blit_cb || !blit_smp || y1 <= y0) return 0;
    if (!upsc_ps) { size_t len; void *code = compile(upsc_ps_src, "ps_5_0", &len);
        if (!code || FAILED(ID3D11Device_CreatePixelShader(dev, code, len, NULL, &upsc_ps))) { free(code); upsc_ps = NULL; return 0; } free(code); }
    int k = 0; while (k < 4 && !(tmp[k].tex && tmp[k].w == s->w && tmp[k].h == s->h && tmp[k].f == s->dxfmt)) k++;
    if (k == 4) {
        k = next++ & 3;
        if (tmp[k].srv) ID3D11ShaderResourceView_Release(tmp[k].srv);
        if (tmp[k].tex) ID3D11Texture2D_Release(tmp[k].tex);
        tmp[k].tex = NULL; tmp[k].srv = NULL;
        D3D11_TEXTURE2D_DESC d = {s->w, s->h, 1, 1, s->dxfmt, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &tmp[k].tex))) { tmp[k].tex = NULL; return 0; }
        if (FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tmp[k].tex, NULL, &tmp[k].srv))) {
            ID3D11Texture2D_Release(tmp[k].tex); tmp[k].tex = NULL; tmp[k].srv = NULL; return 0; }
        tmp[k].w = s->w; tmp[k].h = s->h; tmp[k].f = s->dxfmt;
    }
    D3D11_BOX box = {0, y0, 0, s->w, y1, 1};
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)tmp[k].tex, 0, &box, buf, s->w * bpp, 0);
    ID3D11ShaderResourceView *none[16] = {0};
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 16, none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &s->rtv, NULL); targets_invalidate();
    D3D11_VIEWPORT vp = {0, 0, (float)s->pw, (float)s->ph, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11RasterizerState *rs = state_cache_get(0xB117);
    if (!rs) { D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, FALSE, TRUE, FALSE, FALSE};
               ID3D11Device_CreateRasterizerState(dev, &rd, &rs); state_cache_put(0xB117, rs); }
    ID3D11DeviceContext_RSSetState(ctx, rs);
    uint32_t py0 = (uint32_t)((uint64_t)y0 * s->ph / s->h), py1 = y1 == s->h ? s->ph : (uint32_t)((uint64_t)y1 * s->ph / s->h);
    D3D11_RECT sc = {0, (LONG)py0, (LONG)s->pw, (LONG)py1};
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sc);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    last_blend = last_depth = last_raster = 0;
    float r[4] = {(y0 + 0.5f) / s->h, (y1 - 0.5f) / s->h, 0, 0};
    upload(blit_cb, r, 16);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, upsc_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &tmp[k].srv);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_smp);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &blit_cb);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 16, none);
    memset(&bound_sc, 0xFF, sizeof bound_sc);   /* the draw path sets its own scissor again */
    return 1;
}
static int fxaa_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("MNR_FXAA"); on = e && atoi(e) > 0; if (on) printf("[d3d] FXAA on\n"); } return on; }
/* The scene is smoothed before the menus and HUD are drawn over it: FXAA on the finished picture took small text for
 * jagged edges and broke it up, most of all at low resolutions. Done at the first HUD draw of a frame into a display
 * buffer the scene was drawn to in that frame; a frame without a HUD gets it on the way to the window, as before. */
static uint32_t fxaa_addr, scene_addr; static long fxaa_flip = -10, scene_flip = -10;
static int surf_fxaa(surf_t *s) {
    static ID3D11BlendState *rgb;
    if (!s->rtv || !blit_vs || !blit_cb || !blit_smp || s->dxfmt != DXGI_FORMAT_R8G8B8A8_UNORM) return 0;
    if (!fxaa_ps) { size_t len; void *code = compile(fxaa_ps_src, "ps_5_0", &len);
        if (!code || FAILED(ID3D11Device_CreatePixelShader(dev, code, len, NULL, &fxaa_ps))) fxaa_ps = NULL;
        free(code); if (!fxaa_ps) return 0; }
    if (!rgb) { D3D11_BLEND_DESC bd = {0}; bd.RenderTarget[0].RenderTargetWriteMask = 7; if (FAILED(ID3D11Device_CreateBlendState(dev, &bd, &rgb))) { rgb = NULL; return 0; } }   /* (alpha stays) */
    if (!s->fb_tex) {   /* the copy to read from (also tex_srv's, for a draw that samples its own target) */
        D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(s->tex, &d); d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = 0; d.MiscFlags = 0; d.Usage = D3D11_USAGE_DEFAULT;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd; ID3D11ShaderResourceView_GetDesc(s->srv, &vd);
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &s->fb_tex))) { s->fb_tex = NULL; return 0; }
        if (FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)s->fb_tex, &vd, &s->fb_srv))) { ID3D11Texture2D_Release(s->fb_tex); s->fb_tex = NULL; return 0; }
    }
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)s->fb_tex, (ID3D11Resource *)s->tex);
    ID3D11ShaderResourceView *none[16] = {0};
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 16, none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &s->rtv, NULL); targets_invalidate();
    D3D11_VIEWPORT vp = {0, 0, (float)s->pw, (float)s->ph, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    ID3D11DeviceContext_OMSetBlendState(ctx, rgb, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    last_blend = last_depth = last_raster = 0;
    float c[4] = {1, 1, 1.0f / s->pw, 1.0f / s->ph};
    upload(blit_cb, c, 16);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, fxaa_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &s->fb_srv);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_smp);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &blit_cb);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 16, none);
    memset(&bound_sc, 0xFF, sizeof bound_sc);
    return 1;
}
static ID3D11Texture2D *upl_tex; static ID3D11ShaderResourceView *upl_srv; static uint32_t upl_w, upl_h;

/* ------------------------------------------------------------------ 2D engine (NV3089 scaled image) */
static ID3D11VertexShader *sblit_vs; static ID3D11PixelShader *sblit_ps; static ID3D11Buffer *sblit_cb;
static const char sblit_vs_src[] =
    "cbuffer C : register(b0) { float4 rect; float4 uvr; };   /* rect: x0 y0 x1 y1 in NDC, uvr: u0 v0 u1 v1 */\n"
    "struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "VO main(uint id : SV_VertexID) { VO o; float2 t = float2(id & 1, id >> 1);\n"
    "  o.pos = float4(lerp(rect.x, rect.z, t.x), lerp(rect.y, rect.w, t.y), 0, 1); o.uv = lerp(uvr.xy, uvr.zw, t); return o; }\n";
static const char sblit_ps_src[] =
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t.Sample(s, uv); }\n";


int rsx_gpu_blit(uint32_t src, uint32_t spitch, uint32_t sfmt, uint32_t sw, uint32_t sh, float u0, float v0, float dsdx, float dtdy,
                 uint32_t dst, uint32_t dpitch, uint32_t dfmt, int ox, int oy, int ow, int oh, int cx, int cy, int cw, int ch, uint32_t interp) {
    if (!dev || failed) return 0;
    surf_t *s = surf_find(src, 0);
    {   static long long ta = -2; static int tn; if (ta == -2) { const char *e = getenv("MNR_D3D_TRACE_ADDR"); ta = e ? (long long)strtoull(e, NULL, 16) : -1; }
        if (ta >= 0 && dst <= (uint32_t)ta && (uint32_t)ta < dst + dpitch * (uint32_t)(oy + oh) && tn < 400) {
            uint64_t sum[4] = {0}; for (uint32_t i = 0; i < 4096; i++) for (int k = 0; k < 4; k++) sum[k] += ld_u8(src + i * 256 + (uint32_t)k);
            printf("[trace]   source memory mean %llu %llu %llu %llu, gen %llu surface gen %llu dirty %d\n", sum[0] / 4096, sum[1] / 4096, sum[2] / 4096, sum[3] / 4096,
                   (unsigned long long)rsx_range_gen_now(src, spitch * sh), s ? (unsigned long long)s->guest_gen : 0ull, s ? s->gpu_dirty : -1);
            for (int i = 0; i < NSURF; i++) { surf_t *o = &surfs[i];
                if (o->tex && src < o->addr + surf_bytes(o) && o->addr < src + spitch * sh)
                    printf("[trace]   overlapping surface %d: 0x%08x %ux%u fmt %u pitch %u depth %d dirty %d%s\n", i, o->addr, o->w, o->h, o->rsx_fmt, o->pitch, o->depth, o->gpu_dirty, o == s ? " (source)" : ""); } }
        if (ta >= 0 && ((dst <= (uint32_t)ta && (uint32_t)ta < dst + dpitch * (uint32_t)(oy + oh)) || (src <= (uint32_t)ta && (uint32_t)ta < src + spitch * sh)) && tn++ < 400)
            printf("[trace] flip %ld blit 0x%08x (%s %ux%u fmt %u) %ux%u pitch %u sfmt %u -> 0x%08x pitch %u dfmt %u out %d,%d %dx%d in %.1f,%.1f ds %.3f dt %.3f\n",
                   rsx_flips, src, s ? "surface" : "memory", s ? s->w : 0, s ? s->h : 0, s ? s->rsx_fmt : 0, sw, sh, spitch, sfmt, dst, dpitch, dfmt, ox, oy, ow, oh, u0, v0, dsdx, dtdy); }
    if (!s || s->depth || sfmt == 7 || dfmt == 4) return 0;   /* only 32-bit colour surfaces on the GPU path */
    { static int cpu = -1; if (cpu < 0) cpu = getenv("MNR_D3D_CPUBLIT") != NULL; if (cpu) return 0; }
    {   /* the CPU or an SPU may have written the source since the GPU last had it (the character
         * composite is built in local memory that way, then blitted): take its contents, as binding does */
        uint64_t g = surf_gen(s, s->addr, surf_bytes(s), 1);
        if (g > s->guest_gen) { surf_load_why = 1; surf_load(s); s->guest_gen = g; s->gpu_dirty = 0; s->dirty_h = 0; }
    }
    (void)spitch; (void)sw; (void)sh;
    if (!sblit_vs) {
        size_t len; void *code;
        code = compile(sblit_vs_src, "vs_5_0", &len); ID3D11Device_CreateVertexShader(dev, code, len, NULL, &sblit_vs); free(code);
        code = compile(sblit_ps_src, "ps_5_0", &len); ID3D11Device_CreatePixelShader(dev, code, len, NULL, &sblit_ps); free(code);
        sblit_cb = make_cb(32);
    }
    uint32_t dw = (uint32_t)(ox + ow > cx + cw ? ox + ow : cx + cw), dh = (uint32_t)(oy + oh > cy + ch ? oy + oh : cy + ch);
    surf_t *d = surf_find(dst, 0);
    if (!d || d->w < dw || d->h < dh) d = surf_get(dst, 0, 8, d && d->w > dw ? d->w : dw, d && d->h > dh ? d->h : dh, dpitch, 1, 1, 0);
    if (!d || d == s) return 0;
    ID3D11ShaderResourceView *none[16] = {0};
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 16, none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &d->rtv, NULL); targets_invalidate();
    D3D11_VIEWPORT vp = {0, 0, (float)d->pw, (float)d->ph, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    float bsx = (float)d->pw / d->w, bsy = (float)d->ph / d->h;
    D3D11_RECT sc = {(LONG)((cx > ox ? cx : ox) * bsx), (LONG)((cy > oy ? cy : oy) * bsy),
                     (LONG)ceilf((cx + cw < ox + ow ? cx + cw : ox + ow) * bsx), (LONG)ceilf((cy + ch < oy + oh ? cy + ch : oy + oh) * bsy)};
    D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, FALSE, TRUE, FALSE, FALSE};
    ID3D11RasterizerState *rs = state_cache_get(0xB117);
    if (!rs) { ID3D11Device_CreateRasterizerState(dev, &rd, &rs); state_cache_put(0xB117, rs); }
    ID3D11DeviceContext_RSSetState(ctx, rs);
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sc);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    last_blend = last_depth = last_raster = 0;
    float cbd[8] = {ox / (float)d->w * 2 - 1, 1 - oy / (float)d->h * 2, (ox + ow) / (float)d->w * 2 - 1, 1 - (oy + oh) / (float)d->h * 2,
                    u0 / s->w, v0 / s->h, (u0 + ow * dsdx) / s->w, (v0 + oh * dtdy) / s->h};
    upload(sblit_cb, cbd, sizeof cbd);
    D3D11_SAMPLER_DESC smd = {interp ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP,
                              D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {0}, 0, 0};
    uint64_t k = rsxc_hash64(&smd, sizeof smd, 19);
    ID3D11SamplerState *smp = state_cache_get(k);
    if (!smp) { ID3D11Device_CreateSamplerState(dev, &smd, &smp); state_cache_put(k, smp); }
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(ctx, sblit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, sblit_ps, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &sblit_cb);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &s->srv);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &smp);
    ID3D11DeviceContext_Draw(ctx, 4, 0);
    {   static int on = -1, n; if (on < 0) on = getenv("MNR_D3D_BLITSAVE") != NULL;   /* debug: source and result of each blit */
        if (on && n < 30) { char nm[64]; snprintf(nm, sizeof nm, "blit_%02d_src_%08x.bmp", n, src); save_surface_bmp(s, nm);
                            snprintf(nm, sizeof nm, "blit_%02d_dst_%08x.bmp", n, dst); save_surface_bmp(d, nm); n++; } }
    {   /* rows the blit can reach (output and clip rectangles), not the whole target: see surf_writeback_body */
        int yb = oy + oh < cy + ch ? oy + oh : cy + ch; if (yb < 0) yb = 0; if ((uint32_t)yb > d->h) yb = (int)d->h;
        if ((uint32_t)yb > d->dirty_h) d->dirty_h = (uint32_t)yb;
    }
    surf_drawn(d); d->last_use = ++use_clock;
    return 1;
}
/* a clear of some colour channels only: a quad of the clear colour with those channels writable */
static ID3D11PixelShader *cclr_ps; static ID3D11Buffer *cclr_cb;
static void clear_channels(surf_t *s, const float col[4], UINT8 wmask, const D3D11_RECT *r) {
    if (!wmask) return;
    if (!sblit_vs) {   /* the 2D engine's shaders (same set up as rsx_gpu_blit) */
        size_t len; void *code;
        code = compile(sblit_vs_src, "vs_5_0", &len); ID3D11Device_CreateVertexShader(dev, code, len, NULL, &sblit_vs); free(code);
        code = compile(sblit_ps_src, "ps_5_0", &len); ID3D11Device_CreatePixelShader(dev, code, len, NULL, &sblit_ps); free(code);
        sblit_cb = make_cb(32);
    }
    if (!cclr_ps) {
        static const char src[] = "cbuffer C : register(b0) { float4 col; };\nfloat4 main(float4 pos : SV_Position) : SV_Target { return col; }\n";
        size_t len; void *code = compile(src, "ps_5_0", &len);
        ID3D11Device_CreatePixelShader(dev, code, len, NULL, &cclr_ps); free(code);
        cclr_cb = make_cb(16);
    }
    ID3D11ShaderResourceView *none[16] = {0};
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 16, none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &s->rtv, NULL); targets_invalidate();
    D3D11_VIEWPORT vp = {0, 0, (float)s->pw, (float)s->ph, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11RasterizerState *rs = state_cache_get(0xB117);
    if (!rs) { D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, FALSE, TRUE, FALSE, FALSE};
               ID3D11Device_CreateRasterizerState(dev, &rd, &rs); state_cache_put(0xB117, rs); }
    ID3D11DeviceContext_RSSetState(ctx, rs);
    float csx = (float)s->pw / s->w, csy = (float)s->ph / s->h;
    D3D11_RECT sc = {r->left > 0 ? (LONG)(r->left * csx) : 0, r->top > 0 ? (LONG)(r->top * csy) : 0,
                     r->right < (LONG)s->w ? (LONG)ceilf(r->right * csx) : (LONG)s->pw, r->bottom < (LONG)s->h ? (LONG)ceilf(r->bottom * csy) : (LONG)s->ph};
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sc);
    ID3D11BlendState *bs = state_cache_get(0xC1EA0000ull | wmask);
    if (!bs) { D3D11_BLEND_DESC bd = {0}; bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
               bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
               bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD; bd.RenderTarget[0].RenderTargetWriteMask = wmask;
               ID3D11Device_CreateBlendState(dev, &bd, &bs); state_cache_put(0xC1EA0000ull | wmask, bs); }
    ID3D11DeviceContext_OMSetBlendState(ctx, bs, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    last_blend = last_depth = last_raster = 0;
    float cbd[8] = {-1, 1, 1, -1, 0, 0, 1, 1};
    upload(sblit_cb, cbd, sizeof cbd); upload(cclr_cb, col, 16);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(ctx, sblit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, cclr_ps, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &sblit_cb);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cclr_cb);
    ID3D11DeviceContext_Draw(ctx, 4, 0);
}
void rsx_gpu_reload_range(uint32_t addr, uint32_t size) {
    if (!dev) return;
    for (int i = 0; i < NSURF; i++) {
        surf_t *s = &surfs[i];
        if (s->tex && addr < s->addr + surf_bytes(s) && s->addr < addr + size) {
            surf_load_why = 2; surf_load(s); s->gpu_dirty = 0; s->dirty_h = 0; s->guest_gen = rsx_range_gen_now(s->addr, surf_bytes(s));
        }
    }
}

/* MNR_D3D_SURFSHOT=<flip>: save every live colour surface (RGBA8 ones) as surf_<addr>_<w>x<h>.bmp */
static void save_surface_bmp(surf_t *s, const char *name) {   /* debug: one colour surface to a BMP */
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(s->tex, &d);
    if (d.Format == DXGI_FORMAT_R8_UNORM) {   /* single-channel targets: a grayscale PGM */
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
        ID3D11Texture2D *st = NULL;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) return;
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)s->tex);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            char nm[96]; snprintf(nm, sizeof nm, "%s.pgm", name); FILE *f = fopen(nm, "wb");
            if (f) { fprintf(f, "P5 %u %u 255\n", d.Width, d.Height);
                     for (uint32_t y = 0; y < d.Height; y++) fwrite((const uint8_t *)m.pData + (size_t)y * m.RowPitch, 1, d.Width, f); fclose(f); }
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        }
        ID3D11Texture2D_Release(st);
        return;
    }
    if (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {   /* half-float targets: raw texels to <name>.f16 (u32 w, u32 h, then w*h*4 halfs) */
        DXGI_FORMAT fmt = d.Format;
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
        ID3D11Texture2D *st = NULL; (void)fmt;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) return;
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)s->tex);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            char nm[96]; snprintf(nm, sizeof nm, "%s.f16", name); FILE *f = fopen(nm, "wb");
            if (f) { uint32_t hdr[2] = {d.Width, d.Height}; fwrite(hdr, 4, 2, f);
                     for (uint32_t y = 0; y < d.Height; y++) fwrite((const uint8_t *)m.pData + (size_t)y * m.RowPitch, 8, d.Width, f); fclose(f); }
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        }
        ID3D11Texture2D_Release(st);
        return;
    }
    if (d.Format != DXGI_FORMAT_R8G8B8A8_UNORM) return;
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) return;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)s->tex);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        FILE *f = fopen(name, "wb");
        if (f) {
            uint32_t w = s->w / 2, h = s->h, sz = w * h * 4;   /* every 2nd column (2x AA storage) */
            BITMAPFILEHEADER fh = {0x4D42, sizeof fh + sizeof(BITMAPINFOHEADER) + sz, 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER)};
            BITMAPINFOHEADER ih = {sizeof ih, (LONG)w, -(LONG)h, 1, 32, BI_RGB};
            fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f);
            uint8_t *row = malloc(w * 4);
            for (uint32_t y = 0; y < h; y++) {
                const uint8_t *p = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
                for (uint32_t x = 0; x < w; x++) { row[4 * x] = p[8 * x + 2]; row[4 * x + 1] = p[8 * x + 1]; row[4 * x + 2] = p[8 * x]; row[4 * x + 3] = 255; }
                fwrite(row, 1, w * 4, f);
            }
            free(row); fclose(f);
        }
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    }
    ID3D11Texture2D_Release(st);
}
static void dump_surfaces(void) {
    for (int i = 0; i < NSURF; i++) {
        surf_t *s = &surfs[i];
        int dz = s->depth && s->rsx_fmt == 2;   /* Z24S8 depth: 24-bit depth as gray, stretched over its range */
        if (!s->tex || (s->depth && !dz) || (!dz && s->dxfmt != DXGI_FORMAT_R8G8B8A8_UNORM && s->dxfmt != DXGI_FORMAT_R8_UNORM && s->dxfmt != DXGI_FORMAT_R16G16B16A16_FLOAT)) continue;
        int r8 = s->dxfmt == DXGI_FORMAT_R8_UNORM, f16 = s->dxfmt == DXGI_FORMAT_R16G16B16A16_FLOAT;
        D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(s->tex, &d);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
        ID3D11Texture2D *st = NULL;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) continue;
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)s->tex);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            char name[96]; snprintf(name, sizeof name, "surf_%05ld_%08x_%ux%u_fmt%u.bmp", rsx_flips, s->addr, s->w, s->h, s->rsx_fmt);
            FILE *f = fopen(name, "wb");
            if (f) {
                uint32_t sz = s->w * s->h * 4;
                BITMAPFILEHEADER fh = {0x4D42, sizeof fh + sizeof(BITMAPINFOHEADER) + sz, 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER)};
                BITMAPINFOHEADER ih = {sizeof ih, (LONG)s->w, -(LONG)s->h, 1, 32, BI_RGB};
                fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f);
                uint8_t *row = malloc(s->w * 4);
                uint32_t zlo = 0xFFFFFF, zhi = 0;
                if (dz) for (uint32_t y = 0; y < s->h; y++) { const uint32_t *p = (const uint32_t *)((const uint8_t *)m.pData + (size_t)y * m.RowPitch);
                    for (uint32_t x = 0; x < s->w; x++) { uint32_t z = p[x] & 0xFFFFFF; if (z < zlo) zlo = z; if (z > zhi) zhi = z; } }
                if (dz) printf("[dump] depth 0x%08x %ux%u: range %06x..%06x\n", s->addr, s->w, s->h, zlo, zhi);
                for (uint32_t y = 0; y < s->h; y++) {
                    const uint8_t *p = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
                    for (uint32_t x = 0; x < s->w; x++) {
                        if (dz) { uint32_t z = ((const uint32_t *)p)[x] & 0xFFFFFF; uint8_t g = zhi > zlo ? (uint8_t)((uint64_t)(z - zlo) * 255 / (zhi - zlo)) : 0;
                                  row[4 * x] = row[4 * x + 1] = row[4 * x + 2] = g; row[4 * x + 3] = 255; continue; }
                        if (r8) { row[4 * x] = row[4 * x + 1] = row[4 * x + 2] = p[x]; row[4 * x + 3] = 255; continue; }
                        if (f16) {   /* half floats: R,G,B scaled by MNR_D3D_F16SCALE (default 1/64) into 8 bits */
                            static float sc = 0; if (!sc) { const char *e = getenv("MNR_D3D_F16SCALE"); sc = e ? (float)atof(e) : 1.0f / 64; }
                            for (int k = 0; k < 3; k++) { uint16_t h; memcpy(&h, p + 8 * x + 2 * k, 2); uint32_t e = (h >> 10) & 31, m = h & 1023; float v = e ? ldexpf((float)(m | 1024), (int)e - 25) : ldexpf((float)m, -24); if (h & 0x8000) v = -v;
                                float o = v * sc * 255.0f; row[4 * x + 2 - k] = (uint8_t)(o < 0 ? 0 : o > 255 ? 255 : o); }
                            row[4 * x + 3] = 255; continue; }
                        row[4 * x] = p[4 * x + 2]; row[4 * x + 1] = p[4 * x + 1]; row[4 * x + 2] = p[4 * x]; row[4 * x + 3] = 255; }
                    fwrite(row, 1, s->w * 4, f);
                }
                free(row); fclose(f);
            }
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        }
        ID3D11Texture2D_Release(st);
    }
}
/* The on-screen keyboard's text entry (host.c, osk_overlay), drawn over the picture: a panel with the prompt and the
 * text typed so far, rendered with GDI into a texture each frame it is open (a separate window stayed hidden behind
 * the game in fullscreen). */
static ID3D11Texture2D *osk_tex; static ID3D11ShaderResourceView *osk_srv; static UINT osk_tw, osk_th;
static void draw_osk(D3D11_VIEWPORT pic) {
    WCHAR title[256], text[512];
    if (!osk_overlay(title, 256, text, 512)) return;
    UINT w = (UINT)(pic.Width * 0.62f), h = (UINT)(pic.Height * 0.17f);
    if (w < 320) w = 320; if (h < 90) h = 90;
    if (!osk_tex || osk_tw != w || osk_th != h) {
        if (osk_srv) ID3D11ShaderResourceView_Release(osk_srv); if (osk_tex) ID3D11Texture2D_Release(osk_tex);
        osk_srv = NULL; osk_tex = NULL;
        D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &osk_tex))) { osk_tex = NULL; return; }
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)osk_tex, NULL, &osk_srv);
        osk_tw = w; osk_th = h;
    }
    BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), (LONG)w, -(LONG)h, 1, 32, BI_RGB}};
    void *bits = NULL; HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bm) { DeleteDC(dc); return; }
    HGDIOBJ oldbm = SelectObject(dc, bm);
    RECT r = {0, 0, (LONG)w, (LONG)h};
    HBRUSH edge = CreateSolidBrush(RGB(214, 40, 40)), fill = CreateSolidBrush(RGB(28, 31, 38)), field = CreateSolidBrush(RGB(12, 13, 16));
    FillRect(dc, &r, edge);
    int bdr = (int)h / 30 + 2; RECT in = {bdr, bdr, (LONG)w - bdr, (LONG)h - bdr}; FillRect(dc, &in, fill);
    int th = (int)h / 6, xh = (int)h / 4, pad = (int)h / 8;
    HFONT ft = CreateFontW(-th, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HFONT fx = CreateFontW(-xh, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ oldf = SelectObject(dc, ft); SetTextColor(dc, RGB(200, 205, 215));
    RECT tr = {pad, pad, (LONG)w - pad, pad + th + 4}; DrawTextW(dc, title, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    RECT fr = {pad, tr.bottom + pad / 2, (LONG)w - pad, (LONG)h - pad - th}; FillRect(dc, &fr, field);
    SelectObject(dc, fx); SetTextColor(dc, RGB(255, 255, 255));
    WCHAR shown[520]; swprintf(shown, 520, L"%ls%ls", text, (GetTickCount() / 500) & 1 ? L"" : L"|");   /* blinking caret */
    RECT xr = {fr.left + pad / 2, fr.top, fr.right - pad / 2, fr.bottom};
    SIZE sz; GetTextExtentPoint32W(dc, shown, (int)wcslen(shown), &sz);
    DrawTextW(dc, shown, -1, &xr, (sz.cx > xr.right - xr.left ? DT_RIGHT : DT_LEFT) | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);   /* long text: its end */
    SelectObject(dc, ft); SetTextColor(dc, RGB(150, 155, 165));
    RECT hr = {pad, (LONG)h - pad - th, (LONG)w - pad, (LONG)h - pad / 2};
    DrawTextW(dc, L"Enter: OK     Esc: cancel     Ctrl+V: paste", -1, &hr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    GdiFlush();
    {   /* debug: MNR_OSK_DUMP=1 - the panel as osk_panel.bmp, every 2 s while open (screenshots show only the game's picture) */
        static DWORD last; DWORD now = GetTickCount();
        if (getenv("MNR_OSK_DUMP") && now - last > 2000) { last = now;
            FILE *f = fopen("osk_panel.bmp", "wb");
            if (f) { BITMAPFILEHEADER fh = {0x4D42, (DWORD)(sizeof fh + sizeof bi.bmiHeader + w * h * 4), 0, 0, (DWORD)(sizeof fh + sizeof bi.bmiHeader)};
                     fwrite(&fh, sizeof fh, 1, f); fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f); fwrite(bits, 4, (size_t)w * h, f); fclose(f); } } }
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)osk_tex, 0, NULL, bits, w * 4, 0);
    SelectObject(dc, oldf); SelectObject(dc, oldbm);
    DeleteObject(ft); DeleteObject(fx); DeleteObject(edge); DeleteObject(fill); DeleteObject(field); DeleteObject(bm); DeleteDC(dc);
    D3D11_VIEWPORT vp = {pic.TopLeftX + (pic.Width - (float)w) / 2, pic.TopLeftY + pic.Height * 0.38f, (float)w, (float)h, 0, 1};
    float sc[4] = {1, 1, 0, 0};
    upload(blit_cb, sc, 16);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, blit_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &osk_srv);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_smp);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &blit_cb);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
}


/* The PC build's own indicator, top right over the picture: the voice chat's push-to-talk key (Talking / no
 * microphone / voice chat not running) while it is held, and the game's volume for a moment after - or = changes it.
 * Drawn with GDI into a texture, like the text entry above. */
static ID3D11Texture2D *hud_tex; static ID3D11ShaderResourceView *hud_srv; static UINT hud_tw, hud_th;
static void draw_hud(D3D11_VIEWPORT pic) {
    DWORD now = GetTickCount(), vc = audio_volume_changed;
    int show_vol = vc && now - vc < 1500;
    DWORD mc = voice_mic_changed; int show_mic = mc && now - mc < 2500;
    int held = voice_ptt_mode() ? voice_ptt_held() : (int)voice_talking;
    WCHAR notes[3][96]; int nnotes = np_notices(notes, 3);
    if (!show_vol && !held && !show_mic && !nnotes) return;
    WCHAR talk[64] = L""; COLORREF dot = RGB(230, 50, 50);
    if (held) {
        if (!voice_active) { wcscpy(talk, L"Voice chat not running"); dot = RGB(120, 120, 130); }
        else if (voice_mic_state < 0) { wcscpy(talk, L"No microphone found"); dot = RGB(230, 160, 40); }
        else if (voice_send_state < 0) {
            wcscpy(talk, voice_codec_missing ? L"Needs PS3UPDAT.PUP in MNR folder" : L"Talking (voice can't be sent)"); dot = RGB(230, 160, 40); }
        else wcscpy(talk, L"Talking");
    }
    WCHAR micl[96]; swprintf(micl, 96, L"Mic: %hs", voice_mic_name());
    int show_micl = show_mic || (held && voice_active && voice_mic_state > 0);
    int lines = (held ? 1 : 0) + (show_micl ? 1 : 0) + (show_vol ? 1 : 0) + nnotes;
    UINT lh = (UINT)(pic.Height * 0.045f); if (lh < 22) lh = 22;
    UINT w = lh * (nnotes ? 14 : 9), h = lh * lines + lh / 2;
    if (!hud_tex || hud_tw != w || hud_th != h) {
        if (hud_srv) ID3D11ShaderResourceView_Release(hud_srv); if (hud_tex) ID3D11Texture2D_Release(hud_tex);
        hud_srv = NULL; hud_tex = NULL;
        D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &hud_tex))) { hud_tex = NULL; return; }
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)hud_tex, NULL, &hud_srv);
        hud_tw = w; hud_th = h;
    }
    BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), (LONG)w, -(LONG)h, 1, 32, BI_RGB}};
    void *bits = NULL; HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bm) { DeleteDC(dc); return; }
    HGDIOBJ oldbm = SelectObject(dc, bm);
    RECT r = {0, 0, (LONG)w, (LONG)h};
    HBRUSH bg = CreateSolidBrush(RGB(20, 22, 28)); FillRect(dc, &r, bg); DeleteObject(bg);
    HFONT ft = CreateFontW(-(int)(lh * 0.62f), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HGDIOBJ oldf = SelectObject(dc, ft); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(235, 238, 245));
    int y = (int)lh / 4, pad = (int)lh / 3;
    if (held) {
        int d = (int)lh / 2; HBRUSH b = CreateSolidBrush(dot); HGDIOBJ ob = SelectObject(dc, b); HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
        Ellipse(dc, pad, y + ((int)lh - d) / 2, pad + d, y + ((int)lh - d) / 2 + d);
        SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(b);
        RECT tr = {pad * 2 + d, y, (LONG)(w * 0.6f), y + (LONG)lh}; DrawTextW(dc, talk, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (voice_active && voice_mic_state > 0) {   /* the microphone's level: silent here = wrong device (F8) */
            int x0 = (int)(w * 0.62f), x1 = (int)w - pad, bh = (int)lh / 3, by = y + ((int)lh - bh) / 2;
            float lv = voice_mic_level; int fill = (int)((x1 - x0) * (lv > 0.0001f ? (1.0f + log10f(lv) / 3.0f) : 0));   /* -60..0 dB */
            if (fill < 0) fill = 0; if (fill > x1 - x0) fill = x1 - x0;
            HBRUSH bgb = CreateSolidBrush(RGB(60, 64, 74)), fb = CreateSolidBrush(lv > 0.9f ? RGB(230, 80, 60) : RGB(90, 200, 120));
            RECT br = {x0, by, x1, by + bh}; FillRect(dc, &br, bgb); RECT fr = {x0, by, x0 + fill, by + bh}; FillRect(dc, &fr, fb);
            DeleteObject(bgb); DeleteObject(fb);
        }
        y += (int)lh;
    }
    if (show_micl) {
        SetTextColor(dc, RGB(170, 175, 190));
        RECT tr = {pad, y, (LONG)w - pad, y + (LONG)lh}; DrawTextW(dc, micl, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        SetTextColor(dc, RGB(235, 238, 245));
        y += (int)lh;
    }
    if (show_vol) {
        int v = audio_volume_pct(); WCHAR t[32]; swprintf(t, 32, L"Volume %d%%", v);
        RECT tr = {pad, y, (LONG)(w * 0.48f), y + (LONG)lh}; DrawTextW(dc, t, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        int x0 = (int)(w * 0.5f), x1 = (int)w - pad, seg = (x1 - x0) / 10, bh = (int)lh / 3, by = y + ((int)lh - bh) / 2;
        HBRUSH on = CreateSolidBrush(RGB(90, 200, 120)), off = CreateSolidBrush(RGB(60, 64, 74));
        for (int i = 0; i < 10; i++) { RECT sr = {x0 + i * seg, by, x0 + i * seg + seg - 2, by + bh}; FillRect(dc, &sr, i < v / 10 ? on : off); }
        DeleteObject(on); DeleteObject(off);
        y += (int)lh;
    }
    for (int i = 0; i < nnotes; i++) {   /* friend notices: a blue dot and the text */
        int d = (int)lh / 3; HBRUSH b = CreateSolidBrush(RGB(70, 150, 240)); HGDIOBJ ob = SelectObject(dc, b); HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
        Ellipse(dc, pad, y + ((int)lh - d) / 2, pad + d, y + ((int)lh - d) / 2 + d);
        SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(b);
        RECT tr = {pad * 2 + d, y, (LONG)w - pad, y + (LONG)lh}; DrawTextW(dc, notes[i], -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        y += (int)lh;
    }
    GdiFlush();
    for (UINT i = 0; i < w * h; i++) ((uint8_t *)bits)[4 * i + 3] = 255;
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)hud_tex, 0, NULL, bits, w * 4, 0);
    SelectObject(dc, oldf); SelectObject(dc, oldbm); DeleteObject(ft); DeleteObject(bm); DeleteDC(dc);
    D3D11_VIEWPORT vp = {pic.TopLeftX + pic.Width - (float)w - pic.Height * 0.03f, pic.TopLeftY + pic.Height * 0.03f, (float)w, (float)h, 0, 1};
    float sc[4] = {1, 1, 0, 0};
    upload(blit_cb, sc, 16);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, blit_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &hud_srv);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_smp);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &blit_cb);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
}

/* A race announcement (host.c race_banner: "<name> is out!" in Last Kart Standing), top centre over the picture for
 * 3 s, painted with overlay_text (race_banner_paint) into a texture */
static ID3D11Texture2D *ban_tex; static ID3D11ShaderResourceView *ban_srv; static UINT ban_tw, ban_th; static uint32_t *ban_px;
static void draw_banner(D3D11_VIEWPORT pic) {
    char name[64]; int left = 0, age = 0;
    if (!race_banner(name, sizeof name, &left, &age)) return;
    UINT h = (UINT)(pic.Height * 0.10f); if (h < 40) h = 40;
    UINT w = h * 6;
    if (!ban_tex || ban_tw != w || ban_th != h) {
        if (ban_srv) ID3D11ShaderResourceView_Release(ban_srv); if (ban_tex) ID3D11Texture2D_Release(ban_tex);
        ban_srv = NULL; ban_tex = NULL; free(ban_px); ban_px = malloc((size_t)w * h * 4);
        D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (!ban_px || FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &ban_tex))) { ban_tex = NULL; return; }
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)ban_tex, NULL, &ban_srv);
        ban_tw = w; ban_th = h;
    }
    if (!race_banner_paint(ban_px, (int)w, (int)h, name, left)) return;
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)ban_tex, 0, NULL, ban_px, w * 4, 0);
    float slide = age < 200 ? (float)(200 - age) / 200.0f : 0.0f;   /* drops in */
    D3D11_VIEWPORT vp = {pic.TopLeftX + (pic.Width - (float)w) / 2, pic.TopLeftY + pic.Height * 0.14f - slide * (float)h, (float)w, (float)h, 0, 1};
    float sc[4] = {1, 1, 0, 0};
    upload(blit_cb, sc, 16);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, blit_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &ban_srv);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_smp);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &blit_cb);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
}

/* The speedometer (speedo.h): bottom left beside the racer bar, see-through */
static void draw_speedo(D3D11_VIEWPORT pic) {
    static ID3D11Texture2D *tex; static ID3D11ShaderResourceView *srv; static UINT tw, th; static uint32_t *px;
    static ID3D11PixelShader *ps; static ID3D11BlendState *bs; static int bad;
    int v; if (bad || !speedo(&v)) return;
    UINT h = (UINT)(pic.Height * 0.075f); if (h < 28) h = 28; UINT w = h * 26 / 10;
    if (!ps) {
        size_t len; void *code = compile("Texture2D t : register(t0); SamplerState s : register(s0); float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t.Sample(s, uv); }\n", "ps_5_0", &len);
        D3D11_BLEND_DESC b = {0}; b.RenderTarget[0].BlendEnable = 1; b.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; b.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        b.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD; b.RenderTarget[0].RenderTargetWriteMask = 15;
        if (!code || FAILED(ID3D11Device_CreatePixelShader(dev, code, len, NULL, &ps)) || FAILED(ID3D11Device_CreateBlendState(dev, &b, &bs))) { bad = 1; free(code); return; }
        free(code);
    }
    if (!tex || tw != w || th != h) {
        if (srv) ID3D11ShaderResourceView_Release(srv); if (tex) ID3D11Texture2D_Release(tex);
        srv = NULL; tex = NULL; free(px); px = malloc((size_t)w * h * 4);
        D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (!px || FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &tex))) { tex = NULL; return; }
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tex, NULL, &srv);
        tw = w; th = h;
    }
    if (!speedo_paint(px, (int)w, (int)h, v)) return;
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)tex, 0, NULL, px, w * 4, 0);
    D3D11_VIEWPORT vp = {floorf(pic.TopLeftX + pic.Width * 0.165f), floorf(pic.TopLeftY + pic.Height * 0.87f), (float)w, (float)h, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(ctx, bs, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_smp);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
}

/* MNR_GPU_STATS=1 (debug): the work of a frame as the graphics card counts it, averaged over 300 frames */
static void gpu_stats_flip(void) {
    enum { N = 6 };
    static int on = -1; if (on < 0) on = getenv("MNR_GPU_STATS") != NULL;
    if (!on) return;
    static ID3D11Query *q[N]; static int open = -1; static long frame, n; static double s[5];
    if (!q[0]) { D3D11_QUERY_DESC d = {D3D11_QUERY_PIPELINE_STATISTICS, 0}; for (int i = 0; i < N; i++) if (FAILED(ID3D11Device_CreateQuery(dev, &d, &q[i]))) { on = 0; return; } }
    if (open >= 0) ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)q[open]);
    int cur = (int)(frame % N); D3D11_QUERY_DATA_PIPELINE_STATISTICS d;
    if (frame >= N && ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)q[cur], &d, sizeof d, 0) == S_OK) {
        s[0] += (double)d.IAVertices; s[1] += (double)d.VSInvocations; s[2] += (double)d.IAPrimitives; s[3] += (double)d.CPrimitives; s[4] += (double)d.PSInvocations;
        if (++n == 300) { printf("[gpustats] per frame: %.0f vertices, %.0f vertex shader runs, %.0f primitives (%.0f drawn), %.2f M pixel shader runs\n", s[0] / n, s[1] / n, s[2] / n, s[3] / n, s[4] / n / 1e6); n = 0; memset(s, 0, sizeof s); }
    }
    ID3D11DeviceContext_Begin(ctx, (ID3D11Asynchronous *)q[cur]); open = cur; frame++;
}
/* GPU time per frame: a disjoint query + a timestamp at each flip, read back 4 frames later */
static void gpu_timing_flip(void) {
    enum { N = 6 };
    static ID3D11Query *dj[N], *ts[N]; static int open = -1, have[N]; static long frame;
    if (!ts[0]) {
        D3D11_QUERY_DESC qd = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, qt = {D3D11_QUERY_TIMESTAMP, 0};
        for (int i = 0; i < N; i++) { ID3D11Device_CreateQuery(dev, &qd, &dj[i]); ID3D11Device_CreateQuery(dev, &qt, &ts[i]); }
    }
    int cur = (int)(frame % N);
    if (open >= 0) ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)dj[open]);
    ID3D11DeviceContext_Begin(ctx, (ID3D11Asynchronous *)dj[cur]);
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)ts[cur]);
    have[cur] = 1; open = cur;
    /* the frame between timestamp k and k+1 (both under disjoint k for the frequency) */
    int k = (int)((frame + 2) % N), k1 = (k + 1) % N;
    if (frame >= N && have[k] && have[k1]) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d; UINT64 t0, t1;
        if (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)dj[k], &d, sizeof d, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
            ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)ts[k], &t0, sizeof t0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
            ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)ts[k1], &t1, sizeof t1, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && !d.Disjoint && t1 > t0) {
            rsx_gpu_gpu_ms += (double)(t1 - t0) * 1000.0 / (double)d.Frequency; rsx_gpu_gpu_frames++;
        }
    }
    frame++;
}
/* MNR_BBSHOT=<flip>[,<flip>...]: the window's picture as presented (bb_<flip>.bmp; debug, shows resolution and FXAA) */
static void bb_shot(ID3D11Texture2D *surf) {   /* MNR_BBSHOT_SURF=1: the displayed surface at its own size instead */
    const char *e = getenv("MNR_BBSHOT"); int want = 0;
    for (; e && *e; ) { char *end; long v = strtol(e, &end, 10); if (end == e) break; if (v == rsx_flips) want = 1; e = *end == ',' ? end + 1 : end; }
    if (!want) return;
    ID3D11Texture2D *bb = NULL;
    if (surf && getenv("MNR_BBSHOT_SURF")) { bb = surf; ID3D11Texture2D_AddRef(bb); } else IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&bb);
    if (!bb) return;
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(bb, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D *st = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) {
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)bb);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            char nm[64]; snprintf(nm, sizeof nm, "bb_%ld.bmp", rsx_flips); FILE *f = fopen(nm, "wb");
            if (f) {
                uint32_t sz = d.Width * d.Height * 4;
                BITMAPFILEHEADER fh = {0x4D42, sizeof fh + sizeof(BITMAPINFOHEADER) + sz, 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER)};
                BITMAPINFOHEADER ih = {sizeof ih, (LONG)d.Width, -(LONG)d.Height, 1, 32, BI_RGB};
                fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f);
                uint8_t *row = malloc(d.Width * 4);
                for (uint32_t y = 0; y < d.Height; y++) { const uint8_t *q = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
                    for (uint32_t x = 0; x < d.Width; x++) { row[4 * x] = q[4 * x + 2]; row[4 * x + 1] = q[4 * x + 1]; row[4 * x + 2] = q[4 * x]; row[4 * x + 3] = 255; }
                    fwrite(row, 1, d.Width * 4, f); }
                free(row); fclose(f);
            }
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        }
        ID3D11Texture2D_Release(st);
    }
    ID3D11Texture2D_Release(bb);
}
/* F12 (photo_png_req, host.c): the displayed surface at the size it was drawn at (MNR_RESOLUTION), without the PC's
 * overlays, handed to photo_save_rgba for <MNR>/photos */
static void photo_shot(surf_t *s, const rsx_display_t *dp) {
    if (!s || !s->tex || s->dxfmt != DXGI_FORMAT_R8G8B8A8_UNORM) { printf("[photo] the displayed picture is not one this can save\n"); return; }
    uint32_t w = s->w ? dp->width * s->aa_x * s->pw / s->w : s->pw, h = s->h ? dp->height * s->aa_y * s->ph / s->h : s->ph;
    if (!w || w > s->pw) w = s->pw;
    if (!h || h > s->ph) h = s->ph;
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(s->tex, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) return;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)s->tex);
    D3D11_MAPPED_SUBRESOURCE m; uint8_t *px = malloc((size_t)w * h * 4);
    if (px && SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        for (uint32_t y = 0; y < h; y++) {
            const uint8_t *q = (const uint8_t *)m.pData + (size_t)y * m.RowPitch; uint8_t *o = px + (size_t)y * w * 4;
            for (uint32_t x = 0; x < w; x++) { o[4 * x] = q[4 * x]; o[4 * x + 1] = q[4 * x + 1]; o[4 * x + 2] = q[4 * x + 2]; o[4 * x + 3] = 255; }
        }
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        photo_save_rgba(px, w, h); px = NULL;
    }
    free(px);
    ID3D11Texture2D_Release(st);
}
void rsx_gpu_present(uint32_t buffer) {
    rsx_gpu_zpass_poll();   /* finished occlusion counts into their reports */
    if (!dev || failed) return;
    { const char *e = ENVSTR("MNR_D3D_SURFSHOT"); if (e && atol(e) && rsx_flips % atol(e) == 0 && rsx_flips > 2600) dump_surfaces(); }   /* every <n> flips once in the race (debug) */
    rsx_gpu_sync();
    rsx_display_t d = rsx_display[buffer & 7];
    uint32_t addr = RSX_LOCAL_BASE + d.offset;
    surf_t *s = surf_find(addr, 0);
    ID3D11ShaderResourceView *srv = NULL;
    float sc[4] = {1, 1, 0, 0};
    if (s) { srv = s->srv; sc[0] = (float)d.width * s->aa_x / s->w; sc[1] = (float)d.height * s->aa_y / s->h; sc[2] = 1.0f / s->pw; sc[3] = 1.0f / s->ph; }
    if (s) {   /* a GPU surface: shown as is (below); only a display buffer the CPU wrote gets uploaded */
      if (s->dxfmt == DXGI_FORMAT_R8G8B8A8_UNORM && ENVSTR("MNR_D3D_DARKDUMP")) {   /* debug: a frame much darker than the last one dumps every surface (and the next frame's) */
        static ID3D11Texture2D *row; static float prev = 255; static int events, dump_next;
        if (!row) { D3D11_TEXTURE2D_DESC td = {s->w, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0}; ID3D11Device_CreateTexture2D(dev, &td, NULL, &row); }
        D3D11_BOX b = {0, s->h * 2 / 3, 0, s->w, s->h * 2 / 3 + 1, 1};
        if (row) {
            ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)row, 0, 0, 0, 0, (ID3D11Resource *)s->tex, 0, &b);
            D3D11_MAPPED_SUBRESOURCE m; float mean = 0;
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)row, 0, D3D11_MAP_READ, 0, &m))) {
                const uint8_t *p = m.pData; uint64_t sum = 0; for (uint32_t x = 0; x < s->w; x++) sum += p[4 * x] + p[4 * x + 1] + p[4 * x + 2];
                mean = sum / (3.0f * s->w); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)row, 0);
            }
            if (dump_next) { printf("[darkdump] flip %ld: next frame (mean %.1f)\n", rsx_flips, mean); dump_surfaces(); dump_next = 0; }
            else if (mean < prev * 0.25f && prev > 30 && ENVSTR("MNR_D3D_DARKLOG")) printf("[darkdump] flip %ld: dark frame (mean %.1f, previous %.1f), not dumped\n", rsx_flips, mean, prev), spu_occ_dump(rsx_flips);
            if (0) ;
            else if (mean < prev * 0.25f && prev > 30 && events < 3 && rsx_flips >= atol(getenv("MNR_D3D_DARKDUMP"))) { events++; printf("[darkdump] flip %ld: dark frame (mean %.1f, previous %.1f)\n", rsx_flips, mean, prev); dump_surfaces(); dump_next = 1; }
            prev = mean;
        }
      }
    }
    else if (d.width && d.height) {   /* CPU-written display buffer: upload */
        if (upl_w != d.width || upl_h != d.height) {
            if (upl_tex) { ID3D11ShaderResourceView_Release(upl_srv); ID3D11Texture2D_Release(upl_tex); }
            D3D11_TEXTURE2D_DESC td = {d.width, d.height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
            ID3D11Device_CreateTexture2D(dev, &td, NULL, &upl_tex);
            ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)upl_tex, NULL, &upl_srv);
            upl_w = d.width; upl_h = d.height;
        }
        uint8_t *buf = rsxc_display_rgba(addr, &d);
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)upl_tex, 0, NULL, buf, d.width * 4, 0);
        free(buf);
        srv = upl_srv; sc[2] = 1.0f / upl_w; sc[3] = 1.0f / upl_h;
    }
    RECT cr; GetClientRect(hwnd, &cr);
    UINT cw = cr.right > 0 ? (UINT)cr.right : 1280, ch = cr.bottom > 0 ? (UINT)cr.bottom : 720;
    {   /* the swap chain's buffers follow the window (fullscreen, resizing): a 1280x720 buffer drawn at the window's
         * size showed only its top-left corner */
        static UINT bw = 1280, bh = 720;
        if ((cw != bw || ch != bh) && !IsIconic(hwnd)) {
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
            if (back_rtv) { ID3D11RenderTargetView_Release(back_rtv); back_rtv = NULL; }
            if (SUCCEEDED(IDXGISwapChain_ResizeBuffers(swap, 0, cw, ch, DXGI_FORMAT_UNKNOWN, 0))) { bw = cw; bh = ch; }
            ID3D11Texture2D *bb = NULL;
            IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&bb);
            ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &back_rtv);
            ID3D11Texture2D_Release(bb);
        }
        cw = bw; ch = bh;
    }
    /* the 16:9 picture (MNR_ASPECT: wider) as large as fits, centred (black bars on other shapes of screen) */
    float vw = (float)cw, vh = (float)ch, ar = rsxc_aspect();
    if (vw > vh * ar) vw = vh * ar; else vh = vw / ar;
    D3D11_VIEWPORT vp = {((float)cw - vw) / 2, ((float)ch - vh) / 2, vw, vh, 0, 1};
    ID3D11RenderTargetView *rtv = back_rtv;
    ID3D11ShaderResourceView *none[16] = {0};
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 16, none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL); targets_invalidate();
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    last_blend = last_depth = last_raster = 0;
    float black[4] = {0, 0, 0, 1};
    ID3D11DeviceContext_ClearRenderTargetView(ctx, back_rtv, black);
    if (srv) {
        float tw = sc[2] > 0 ? 1.0f / sc[2] : 0, th = sc[3] > 0 ? 1.0f / sc[3] : 0;   /* its texture's size, and the picture's in it */
        uint32_t uw = (uint32_t)(sc[0] * tw + 0.5f), uh = (uint32_t)(sc[1] * th + 0.5f); float sharp = 0;
        int fxaa = fxaa_on() && !(s && s->addr == fxaa_addr && fxaa_flip >= rsx_flips - 1);   /* (not twice: done before the HUD) */
        int up = rsxc_upscale((float)uw, (float)uh, vw, vh, &sharp) && up_ready(uw, uh);
        upload(blit_cb, sc, 16);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
        if (fxaa_on() && !fxaa_ps) { size_t len; void *code = compile(fxaa_ps_src, "ps_5_0", &len);
            if (!code || FAILED(ID3D11Device_CreatePixelShader(dev, code, len, NULL, &fxaa_ps))) fxaa_ps = NULL; free(code); }
        ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_smp);
        ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &blit_cb);
        if (up) {   /* the copy with its brightness, then the window from that */
            D3D11_VIEWPORT uvp = {0, 0, (float)uw, (float)uh, 0, 1};
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &up_rtv, NULL);
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &uvp);
            ID3D11DeviceContext_PSSetShader(ctx, up_pre_ps[fxaa], NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
            ID3D11DeviceContext_Draw(ctx, 3, 0);
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
            float uc[4] = {(float)uw, (float)uh, sharp, 0};
            upload(blit_cb, uc, 16);
            srv = up_srv;
        }
        ID3D11DeviceContext_PSSetShader(ctx, up ? up_ps : fxaa && fxaa_ps ? fxaa_ps : blit_ps, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
    }
    draw_osk(vp);
    draw_hud(vp);
    draw_speedo(vp);
    draw_banner(vp);
    bb_shot(s ? s->tex : NULL);
    if (photo_png_req) { photo_png_req = 0; photo_shot(s, &d); }
    {   LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a);
        IDXGISwapChain_Present(swap, 0, 0);
        QueryPerformanceCounter(&b); rsx_gpu_present_ms += (double)(b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart; }
    vb_frame_end(); gpu_timing_flip(); gpu_stats_flip();
    if (rsxc_dynres()) {   /* (rsx_gpu_common.c) */
        static ID3D11Query *q[4]; static unsigned k; BOOL done = TRUE; int late = 0;
        if (!q[0]) { D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0}; for (int i = 0; i < 4; i++) if (FAILED(ID3D11Device_CreateQuery(dev, &qd, &q[i]))) q[i] = NULL; }
        if (q[k & 3]) ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)q[k & 3]);
        if (k && q[(k - 1) & 3]) late = ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)q[(k - 1) & 3], &done, sizeof done, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK;
        k++;
        if (rsxc_dyn_flip(late))
            for (int i = 0; i < NSURF; i++) {   /* made again at the new size when next drawn to, from what they hold now */
                surf_t *o = &surfs[i]; uint32_t pw, ph;
                if (!o->tex) continue;
                rsxc_target_size(o->w, o->h, (int)o->swizzled, &pw, &ph);
                if (pw != o->pw || ph != o->ph) { wb_why = 3; surf_writeback(o); surf_free(o); }
            }
    }
}

/* screenshot of the presented frame (for MNR_SHOT in D3D mode): reads the display surface back */
int rsx_gpu_read_display(uint32_t buffer, uint32_t *bgrx, uint32_t w, uint32_t h) {
    if (!dev) return 0;
    rsx_display_t d = rsx_display[buffer & 7];
    surf_t *s = surf_find(RSX_LOCAL_BASE + d.offset, 0);
    if (!s) return 0;
    SURF_SET_DIRTY(s); s->dirty_h = s->h; wb_why = 9; surf_writeback(s);   /* bring guest memory up to date, then the caller reads it */
    (void)bgrx; (void)w; (void)h;
    return 1;
}

/* ------------------------------------------------------------------ setup */
int rsx_gpu_init(void *wnd) {
    HWND window = (HWND)wnd;
    hwnd = window;
    DXGI_SWAP_CHAIN_DESC sd = {0};
    sd.BufferDesc.Width = 1280; sd.BufferDesc.Height = 720; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2;
    sd.OutputWindow = window; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0, got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &sd, &swap, &dev, &got, &ctx);
    if (FAILED(hr)) {   /* no usable GPU: say so instead of running on without a picture (the launcher explains exit code 3) */
        printf("[d3d] device creation failed (0x%08lx)\n", (unsigned long)hr); fflush(stdout);
        char msg[256];
        snprintf(msg, sizeof msg, "Direct3D 11 couldn't start (error 0x%08lX).\n\nThe game needs a graphics card and driver with Direct3D 11 (feature level 11.0). Updating the graphics driver may help.", (unsigned long)hr);
        MessageBoxA(NULL, msg, "ModNation Racers", MB_OK | MB_ICONERROR);
        ExitProcess(3);
    }
    {   /* DXGI's Alt+Enter went to exclusive fullscreen at the monitor's mode with our 1280x720 buffers: only a corner
         * showed. The window procedure (present.c) does borderless fullscreen instead. */
        IDXGIFactory *f = NULL;
        if (SUCCEEDED(IDXGISwapChain_GetParent(swap, &IID_IDXGIFactory, (void **)&f))) {
            IDXGIFactory_MakeWindowAssociation(f, window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
            IDXGIFactory_Release(f);
        }
    }
    ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11DeviceContext1, (void **)&ctx1);
    rsxc_zq_register(&d3d_zq); rsxc_sh_register(&d3d_sh);   /* (rsx_gpu_common.c: occlusion reports, shader cache) */
    lazy_init();
    ID3D11Texture2D *bb = NULL;
    IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&bb);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &back_rtv);
    ID3D11Texture2D_Release(bb);
    cb_vpc = make_cb(468 * 16); cb_draw = make_cb(sizeof(draw_cb_t)); cb_fpc = make_cb(FP_MAX_INSNS * 16); cb_fpd = make_cb(sizeof(fpd_cb_t)); blit_cb = make_cb(16);
    src_buf = malloc(1 << 20);
    size_t len; void *code;
    code = compile(blit_vs_src, "vs_5_0", &len); ID3D11Device_CreateVertexShader(dev, code, len, NULL, &blit_vs); free(code);
    code = compile(blit_ps_src, "ps_5_0", &len); ID3D11Device_CreatePixelShader(dev, code, len, NULL, &blit_ps); free(code);
    D3D11_SAMPLER_DESC smd = {D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {0}, 0, D3D11_FLOAT32_MAX};
    ID3D11Device_CreateSamplerState(dev, &smd, &blit_smp);
    printf("[d3d] Direct3D 11 backend ready (feature level 0x%x)\n", (unsigned)got);
    {   /* which GPU, for the [perf] lines */
        IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; DXGI_ADAPTER_DESC ds;
        if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&xd)) && SUCCEEDED(IDXGIDevice_GetAdapter(xd, &ad)) && SUCCEEDED(IDXGIAdapter_GetDesc(ad, &ds)))
            printf("[sys] GPU %ls, %u MB video memory\n", ds.Description, (unsigned)(ds.DedicatedVideoMemory >> 20));
        if (ad) IDXGIAdapter_Release(ad);
        if (xd) IDXGIDevice_Release(xd);
    }
    return 0;
}
#endif /* _WIN32 */
