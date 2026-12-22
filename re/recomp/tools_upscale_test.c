/* Runs the real shaders of rsx_upscale.h on a still picture with Direct3D 11, without the game (not part of the game
 * binary), and times them with GPU timestamps.
 *   clang -O1 -w tools_upscale_test.c -o upscale_test.exe -ld3d11 -ld3dcompiler_47 -ldxguid
 *   upscale_test in.rgba w h out.rgba W H upscale(0/1) fxaa(0/1) sharp(0..100) [frames to time]
 * in / out: raw 8-bit R,G,B,A pixels. */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rsx_upscale.h"

static ID3D11Device *dev; static ID3D11DeviceContext *ctx;
static ID3D10Blob *cc(const char *src, const char *prof) {
    char *extra = getenv("UPS_DEFS"), *b = malloc(strlen(src) + (extra ? strlen(extra) : 0) + 2); *b = 0;   /* tuning: more #defines, | = new line */
    if (extra) { strcpy(b, extra); for (char *p = b; *p; p++) if (*p == '|') *p = '\n'; strcat(b, "\n"); }
    strcat(b, src);
    ID3D10Blob *c = NULL, *e = NULL;
    if (FAILED(D3DCompile(b, strlen(b), "ups", NULL, NULL, "main", prof, D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &c, &e))) { printf("%s\n", (char *)ID3D10Blob_GetBufferPointer(e)); exit(1); }
    if (getenv("UPS_ASM")) { ID3D10Blob *d; D3DDisassemble(ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), 0, NULL, &d); puts(ID3D10Blob_GetBufferPointer(d)); }
    free(b); return c;
}
static ID3D11PixelShader *ps(const char *src) {
    ID3D10Blob *c = cc(src, "ps_5_0"); ID3D11PixelShader *p; ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), NULL, &p); return p;
}
typedef struct { ID3D11Texture2D *t; ID3D11ShaderResourceView *s; ID3D11RenderTargetView *r; int w, h; } tex_t;
static tex_t mk(int w, int h, const void *px) {
    tex_t o = {.w = w, .h = h};
    D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
    D3D11_SUBRESOURCE_DATA sd = {px, w * 4, 0};
    ID3D11Device_CreateTexture2D(dev, &d, px ? &sd : NULL, &o.t);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)o.t, NULL, &o.s); ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)o.t, NULL, &o.r);
    return o;
}
static ID3D11Buffer *cb;
static void pass(tex_t *dst, tex_t *src, ID3D11PixelShader *p, float a, float b, float c, float d) {
    float k[4] = {a, b, c, d}; ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, k, 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &dst->r, NULL);
    D3D11_VIEWPORT vp = {0, 0, dst->w, dst->h, 0, 1}; ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &src->s); ID3D11DeviceContext_PSSetShader(ctx, p, NULL, 0);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
}
int main(int n, char **v) {
    if (n < 10) return 2;
    int w = atoi(v[2]), h = atoi(v[3]), W = atoi(v[5]), H = atoi(v[6]), up = atoi(v[7]), fx = atoi(v[8]), frames = n > 10 ? atoi(v[10]) : 0; float sharp = atof(v[9]) / 100;
    uint8_t *px = malloc(w * h * 4); FILE *f = fopen(v[1], "rb"); if (!f || fread(px, 4, w * h, f) != (size_t)w * h) return 2; fclose(f);
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, NULL, &ctx))) return 3;
    static const char vss[] = "struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
        "VO main(uint id : SV_VertexID) { VO o; float2 p = float2((id << 1) & 2, id & 2); o.uv = p; o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n";
    ID3D10Blob *c = cc(vss, "vs_5_0"); ID3D11VertexShader *vs; ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), NULL, &vs);
    ID3D11PixelShader *p_pic = ps(UPS_HLSL_PIC), *p_fx = ps(UPS_HLSL_FXAA), *p_pre = ps(UPS_HLSL_PRE), *p_prefx = ps(UPS_HLSL_PRE_FXAA), *p_up = ps(UPS_HLSL_UP);
    D3D11_BUFFER_DESC bd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER}; ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb);
    D3D11_SAMPLER_DESC sm = {D3D11_FILTER_MIN_MAG_MIP_LINEAR, 3, 3, 3, 0, 1, D3D11_COMPARISON_NEVER, {0}, 0, D3D11_FLOAT32_MAX}; ID3D11SamplerState *smp; ID3D11Device_CreateSamplerState(dev, &sm, &smp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &smp); ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cb);
    tex_t src = mk(w, h, px), mid = mk(w, h, NULL), dst = mk(W, H, NULL);
    ID3D11Query *dj, *q0, *q1; D3D11_QUERY_DESC qd = {D3D11_QUERY_TIMESTAMP_DISJOINT}, qt = {D3D11_QUERY_TIMESTAMP};
    ID3D11Device_CreateQuery(dev, &qd, &dj); ID3D11Device_CreateQuery(dev, &qt, &q0); ID3D11Device_CreateQuery(dev, &qt, &q1);
    ID3D11DeviceContext_Begin(ctx, (void *)dj);
    for (int i = 0; i < (frames ? frames * 2 : 1); i++) {
        if (i == frames) ID3D11DeviceContext_End(ctx, (void *)q0);   /* (the first half warms the clocks up) */
        if (up) { pass(&mid, &src, fx ? p_prefx : p_pre, 1, 1, 1.0f / w, 1.0f / h); pass(&dst, &mid, p_up, w, h, sharp, 0); }
        else pass(&dst, &src, fx ? p_fx : p_pic, 1, 1, 1.0f / w, 1.0f / h);
        if (frames && i % 50 == 49) ID3D11DeviceContext_Flush(ctx);
    }
    ID3D11DeviceContext_End(ctx, (void *)q1); ID3D11DeviceContext_End(ctx, (void *)dj);
    if (frames) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dd; UINT64 a, b;
        while (ID3D11DeviceContext_GetData(ctx, (void *)dj, &dd, sizeof dd, 0) != S_OK) Sleep(1);
        ID3D11DeviceContext_GetData(ctx, (void *)q0, &a, 8, 0); ID3D11DeviceContext_GetData(ctx, (void *)q1, &b, 8, 0);
        printf("%dx%d -> %dx%d upscale %d fxaa %d: %.3f ms a frame%s\n", w, h, W, H, up, fx, (b - a) * 1000.0 / dd.Frequency / frames, dd.Disjoint ? " (disjoint)" : "");
    }
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(dst.t, &d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *st; ID3D11Device_CreateTexture2D(dev, &d, NULL, &st); ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)dst.t);
    D3D11_MAPPED_SUBRESOURCE m; ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m);
    f = fopen(v[4], "wb"); if (!f) return 2;
    for (int y = 0; y < H; y++) fwrite((uint8_t *)m.pData + (size_t)y * m.RowPitch, 4, W, f);
    fclose(f);
    return 0;
}
