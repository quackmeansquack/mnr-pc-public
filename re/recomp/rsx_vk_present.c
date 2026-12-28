/* Linux only; Windows: rsx_d3d.c (rsx_gpu_present, draw_osk, draw_hud, bb_shot) */
#ifndef _WIN32
/* The Vulkan backend's presentation: the displayed surface is drawn into a composition image the size of the window's
 * swap chain (the 16:9 picture as large as fits, centred, black bars elsewhere; MNR_FXAA=1 smooths it on the way,
 * MNR_UPSCALE=1 enlarges a smaller one with rsx_upscale.h), the PC build's overlays go over it (the on-screen
 * keyboard's text entry and the HUD: push-to-talk, volume, friend
 * notices), and rsx_vk_dev.c blits the result onto the swap chain image. The overlays are drawn on the CPU with
 * overlay_text.c (stb_truetype, the system's sans-serif font) into B8G8R8A8 canvases with rsx_d3d.c's GDI layout,
 * colours and sizes (proportional to the picture), uploaded while shown and alpha-blended over the picture.
 * MNR_BBSHOT=<flip>[,<flip>...]: the composed picture as bb_<flip>.bmp (as rsx_d3d.c; with MNR_HEADLESS=1 the picture is
 * composed at the displayed surface's size, at least 1280x720, only for those flips). Debug: MNR_OSK_DUMP=1 (the panel
 * as osk_panel.bmp every 2 s, rsx_d3d.c), MNR_VK_OSK_TEST=<text> (the text-entry panel with that text while the game
 * has none open), MNR_VK_HUD_TEST=1 (the HUD's volume and microphone lines and a sample notice). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include "plat.h"
#include "runtime.h"
#include "host.h"
#include "audio.h"
#include "voice.h"
#include "rsx.h"
#include "rsx_gpu.h"
#include "rsx_upscale.h"
#include "rsx_vk.h"
#include "overlay_text.h"

static vkimg_t comp;                         /* the composed picture (R8G8B8A8, GENERAL) */
static VkPipeline pipe_pic, pipe_fxaa, pipe_ovl;
static VkSampler smp_lin, smp_near;
static int init_state;                       /* 0 not yet, 1 ready, -1 failed */
typedef struct { float rect[4], uvr[4], px[4]; } pres_pc_t;   /* rect: x0 y0 x1 y1 in NDC (y down), uvr: u0 v0 u1 v1, px: texel size (the upscale: size, sharpening) */

static const char vs_src[] =
    "#version 450\nlayout(push_constant) uniform PC { vec4 rect; vec4 uvr; vec4 px; } pc;\nlayout(location = 0) out vec2 uv;\n"
    "void main() { vec2 t = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1); gl_Position = vec4(mix(pc.rect.xy, pc.rect.zw, t), 0.0, 1.0); uv = mix(pc.uvr.xy, pc.uvr.zw, t); }\n";
/* the picture's shaders are rsx_upscale.h's (shared with rsx_d3d.c). MNR_UPSCALE=1 (rsxc_upscale): the picture copied at
 * its own size (with FXAA, if on) into up_im, brightness in alpha, then onto the composition with the upscale */
static vkimg_t up_im; static VkPipeline pipe_pre, pipe_up;
static const char fs_ovl_src[] =
    "#version 450\nlayout(set = 0, binding = 0) uniform sampler2D t;\nlayout(location = 0) in vec2 uv;\nlayout(location = 0) out vec4 o;\n"
    "void main() { o = texture(t, uv); }\n";

static int fxaa_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("MNR_FXAA"); on = e && atoi(e) > 0; if (on) printf("[vk] FXAA on\n"); } return on; }

static VkShaderModule module(const char *src, int kind) {
    size_t n; uint32_t *c = vk_spirv(src, kind, &n, 0, NULL);
    if (!c) return VK_NULL_HANDLE;
    VkShaderModule m = vk_module(c, n); free(c);
    return m;
}
static VkPipeline pipeline(VkShaderModule vs, VkShaderModule fs, int blend) {
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main"}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba = {blend, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD,
                                               VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, 0xF};
    VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &cba};
    static const VkDynamicState dyn_st[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn_st};
    VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &cf, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 2, st, &vin, &ia, NULL, &vps, &rs, &ms, &ds, &cbs, &dyn, vk.pl1};
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(vk.dev, vk.pcache, 1, &gp, NULL, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
    return p;
}
static int pres_init(void) {
    if (init_state) return init_state > 0;
    init_state = -1;
    VkShaderModule vs = module(vs_src, 0), fp = module(UPS_GLSL_PIC, 1), ff = module(UPS_GLSL_FXAA, 1), fo = module(fs_ovl_src, 1);
    if (vs && fp) pipe_pic = pipeline(vs, fp, 0);
    if (vs && ff) pipe_fxaa = pipeline(vs, ff, 0);
    if (vs && fo) pipe_ovl = pipeline(vs, fo, 1);
    VkShaderModule all[4] = {vs, fp, ff, fo};
    for (int i = 0; i < 4; i++) if (all[i]) vkDestroyShaderModule(vk.dev, all[i], NULL);
    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR; sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; sci.maxAnisotropy = 1; sci.maxLod = 0;
    if (vkCreateSampler(vk.dev, &sci, NULL, &smp_lin) != VK_SUCCESS) smp_lin = VK_NULL_HANDLE;
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    if (vkCreateSampler(vk.dev, &sci, NULL, &smp_near) != VK_SUCCESS) smp_near = VK_NULL_HANDLE;
    if (!pipe_pic || !pipe_ovl || !smp_lin || !smp_near) { printf("[vk] presentation shaders failed: nothing is shown\n"); return 0; }
    if (!pipe_fxaa) printf("[vk] the FXAA shader failed: MNR_FXAA is ignored\n");
    init_state = 1;
    return 1;
}

static int up_ready(uint32_t w, uint32_t h) {   /* the upscale's pipelines and a w x h up_im; 0: not possible */
    static int bad;
    if (bad) return 0;
    if (!pipe_up) {
        VkShaderModule vs = module(vs_src, 0), fp = module(fxaa_on() ? UPS_GLSL_PRE_FXAA : UPS_GLSL_PRE, 1), fu = module(UPS_GLSL_UP, 1);
        if (vs && fp) pipe_pre = pipeline(vs, fp, 0);
        if (vs && fu) pipe_up = pipeline(vs, fu, 0);
        VkShaderModule all[3] = {vs, fp, fu};
        for (int i = 0; i < 3; i++) if (all[i]) vkDestroyShaderModule(vk.dev, all[i], NULL);
        if (!pipe_pre || !pipe_up) { bad = 1; printf("[vk] the upscale shaders failed: MNR_UPSCALE is ignored\n"); return 0; }
    }
    if (up_im.img && up_im.w == w && up_im.h == h) return 1;
    vki_destroy(&up_im);
    if (vki_create(&up_im, VK_FORMAT_R8G8B8A8_UNORM, w, h, 1, 1, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) return 1;
    bad = 1; printf("[vk] no %ux%u image for the upscale: MNR_UPSCALE is ignored\n", w, h);
    return 0;
}

/* one textured quad at x, y, w, h (pixels of dst, the image being drawn), sampling uvr of im */
static void quad_on(const vkimg_t *dst, const vkimg_t *im, VkPipeline p, VkSampler smp, float x, float y, float w, float h, const float uvr[4], const float px[4]) {
    vkCmdBindPipeline(vk_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    VkViewport vp = {x, y, w, h, 0, 1};
    vkCmdSetViewport(vk_cb, 0, 1, &vp);
    int32_t sx = (int32_t)floorf(x), sy = (int32_t)floorf(y);
    if (sx < 0) sx = 0; if (sy < 0) sy = 0;
    int32_t ex = (int32_t)ceilf(x + w), ey = (int32_t)ceilf(y + h);
    if (ex > (int32_t)dst->w) ex = (int32_t)dst->w; if (ey > (int32_t)dst->h) ey = (int32_t)dst->h;
    if (ex <= sx || ey <= sy) return;
    VkRect2D sc = {{sx, sy}, {(uint32_t)(ex - sx), (uint32_t)(ey - sy)}};
    vkCmdSetScissor(vk_cb, 0, 1, &sc);
    VkDescriptorImageInfo ii = {smp, im->view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wd = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vk.PushDescriptorSet(vk_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pl1, 0, 1, &wd);
    pres_pc_t pc = {{-1, -1, 1, 1}, {uvr[0], uvr[1], uvr[2], uvr[3]}, {px ? px[0] : 0, px ? px[1] : 0, px ? px[2] : 0, 0}};
    vkCmdPushConstants(vk_cb, vk.pl1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    vkCmdDraw(vk_cb, 4, 1, 0, 0);
}
static void quad(const vkimg_t *im, VkPipeline p, VkSampler smp, float x, float y, float w, float h, const float uvr[4], const float px[4]) { quad_on(&comp, im, p, smp, x, y, w, h, uvr, px); }

/* ------------------------------------------------------------------ overlays (CPU canvases, uploaded while shown) */
typedef struct { vkimg_t im; uint32_t *px; int w, h; } ovl_t;
static ovl_t osk_o, hud_o, ban_o, spd_o;
static ovl_canvas ovl_begin(ovl_t *o, int w, int h) {   /* a canvas of w x h (and an image of that size) */
    ovl_canvas c = {NULL, 0, 0, 0};
    if (!o->im.img || o->w != w || o->h != h) {
        vki_destroy(&o->im); free(o->px); o->px = NULL; o->w = o->h = 0;
        if (!vki_create(&o->im, VK_FORMAT_B8G8R8A8_UNORM, (uint32_t)w, (uint32_t)h, 1, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return c;
        if (!(o->px = malloc((size_t)w * h * 4))) { vki_destroy(&o->im); return c; }
        o->w = w; o->h = h;
    }
    c.px = o->px; c.w = c.stride = w; c.h = h;
    return c;
}
static int ovl_upload(ovl_t *o) {   /* (before the composition pass) */
    VkBuffer b; VkDeviceSize off;
    uint32_t n = (uint32_t)o->w * (uint32_t)o->h * 4;
    uint8_t *p = vk_stage(n, &b, &off);
    if (!p) return 0;
    memcpy(p, o->px, n);
    vk_xfer();
    VkBufferImageCopy r = {off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)o->w, (uint32_t)o->h, 1}};
    vkCmdCopyBufferToImage(vk_cb, b, o->im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    vk_wrote();
    return 1;
}
static int u16f(uint16_t *o, int cap, const char *fmt, ...) {   /* printf into UTF-16 (the overlays' strings) */
    char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    int n = plat_utf8_to_utf16(b, o, cap);
    if (!n && cap) o[0] = 0;
    return n;
}
static size_t u16len(const uint16_t *s) { size_t n = 0; while (s[n]) n++; return n; }
static void bmp_save(const char *path, const uint32_t *px, int w, int h) {   /* top-down 32-bit BMP of B,G,R,A pixels */
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t sz = (uint32_t)w * (uint32_t)h * 4, off = 54, tot = off + sz, hs = 40, pl = 1 | (32u << 16), uw = (uint32_t)w, nh = (uint32_t)-(int32_t)h;
    uint8_t hd[54] = {'B', 'M'};
    memcpy(hd + 2, &tot, 4); memcpy(hd + 10, &off, 4); memcpy(hd + 14, &hs, 4);
    memcpy(hd + 18, &uw, 4); memcpy(hd + 22, &nh, 4); memcpy(hd + 26, &pl, 4); memcpy(hd + 34, &sz, 4);
    fwrite(hd, 1, sizeof hd, f); fwrite(px, 4, (size_t)w * h, f);
    fclose(f);
}
#define RGB(r, g, b) (0xFF000000u | (uint32_t)(r) << 16 | (uint32_t)(g) << 8 | (uint32_t)(b))

/* The on-screen keyboard's text entry (host.c, osk_overlay): a panel with the prompt and the text typed so far
 * (rsx_d3d.c draw_osk's layout). Returns 1 with the panel's place when it is shown. */
static int osk_prepare(float px, float py, float pw, float ph, float *ox, float *oy) {
    uint16_t title[256], text[512];
    if (!osk_overlay(title, 256, text, 512)) {
        const char *t = getenv("MNR_VK_OSK_TEST");   /* debug: the panel with this text */
        if (!t) return 0;
        u16f(title, 256, "Name your creation (MNR_VK_OSK_TEST)"); u16f(text, 512, "%s", t);
    }
    int w = (int)(pw * 0.62f), h = (int)(ph * 0.17f);
    if (w < 320) w = 320; if (h < 90) h = 90;
    ovl_canvas c = ovl_begin(&osk_o, w, h);
    if (!c.px) return 0;
    ovl_clear(&c, RGB(214, 40, 40));   /* the red edge */
    int bdr = h / 30 + 2;
    ovl_fill_rect(&c, bdr, bdr, w - 2 * bdr, h - 2 * bdr, RGB(28, 31, 38));
    int th = h / 6, xh = h / 4, pad = h / 8;
    int tb = pad + th + 4;   /* the title line's bottom */
    ovl_draw_text(&c, title, -1, pad, pad, w - 2 * pad, th + 4, th, 1, RGB(200, 205, 215), OVL_LEFT | OVL_ELLIPSIS);
    int fl = pad, ft = tb + pad / 2, fr = w - pad, fb = h - pad - th;
    ovl_fill_rect(&c, fl, ft, fr - fl, fb - ft, RGB(12, 13, 16));
    uint16_t shown[520]; size_t n = u16len(text);
    memcpy(shown, text, n * 2);
    if (!((plat_tick_ms32() / 500) & 1)) shown[n++] = '|';   /* blinking caret */
    shown[n] = 0;
    int xl = fl + pad / 2, xr = fr - pad / 2;
    int tw = ovl_text_width(shown, -1, xh, 0);
    ovl_draw_text(&c, shown, -1, xl, ft, xr - xl, fb - ft, xh, 0, RGB(255, 255, 255), (tw > xr - xl ? OVL_RIGHT : OVL_LEFT) | OVL_VCENTER);   /* long text: its end */
    uint16_t hint[64]; u16f(hint, 64, "Enter: OK     Esc: cancel     Ctrl+V: paste");
    ovl_draw_text(&c, hint, -1, pad, h - pad - th, w - 2 * pad, th - pad / 2 + pad, th, 1, RGB(150, 155, 165), OVL_RIGHT | OVL_VCENTER);
    {   /* debug: MNR_OSK_DUMP=1 - the panel as osk_panel.bmp, every 2 s while open */
        static uint32_t last; uint32_t now = plat_tick_ms32();
        if (getenv("MNR_OSK_DUMP") && now - last > 2000) { last = now; bmp_save("osk_panel.bmp", c.px, w, h); }
    }
    if (!ovl_upload(&osk_o)) return 0;
    *ox = floorf(px + (pw - (float)w) / 2); *oy = floorf(py + ph * 0.38f);
    return 1;
}

/* The PC build's own indicator, top right over the picture (rsx_d3d.c draw_hud): the voice chat's push-to-talk key
 * (Talking / no microphone / voice chat not running) while it is held, the microphone for a moment after F8 changed it,
 * the game's volume for a moment after - or = changed it, and friend notices (np_notices). */
static int hud_prepare(float px, float py, float pw, float ph, float *ox, float *oy) {
    (void)py;
    uint32_t now = plat_tick_ms32(), vc = (uint32_t)audio_volume_changed;
    int test = getenv("MNR_VK_HUD_TEST") != NULL;   /* debug: the volume and microphone lines and a sample notice */
    int show_vol = test || (vc && now - vc < 1500);
    uint32_t mc = (uint32_t)voice_mic_changed; int show_mic = test || (mc && now - mc < 2500);
    int held = voice_ptt_mode() ? voice_ptt_held() : (int)voice_talking;
    uint16_t notes[3][96]; int nnotes = np_notices(notes, 3);
    if (test && nnotes < 3) u16f(notes[nnotes++], 96, "Friend is online (MNR_VK_HUD_TEST)");
    if (!show_vol && !held && !show_mic && !nnotes) return 0;
    uint16_t talk[64]; talk[0] = 0; uint32_t dot = RGB(230, 50, 50);
    if (held) {
        if (!voice_active) { u16f(talk, 64, "Voice chat not running"); dot = RGB(120, 120, 130); }
        else if (voice_mic_state < 0) { u16f(talk, 64, "No microphone found"); dot = RGB(230, 160, 40); }
        else if (voice_send_state < 0) { u16f(talk, 64, voice_codec_missing ? "Needs PS3UPDAT.PUP in MNR folder" : "Talking (voice can't be sent)"); dot = RGB(230, 160, 40); }
        else u16f(talk, 64, "Talking");
    }
    uint16_t micl[96]; u16f(micl, 96, "Mic: %s", voice_mic_name());
    int show_micl = show_mic || (held && voice_active && voice_mic_state > 0);
    int lines = (held ? 1 : 0) + (show_micl ? 1 : 0) + (show_vol ? 1 : 0) + nnotes;
    int lh = (int)(ph * 0.045f); if (lh < 22) lh = 22;
    int w = lh * (nnotes ? 14 : 9), h = lh * lines + lh / 2;
    ovl_canvas c = ovl_begin(&hud_o, w, h);
    if (!c.px) return 0;
    ovl_clear(&c, RGB(20, 22, 28));
    int fh = (int)(lh * 0.62f);
    uint32_t fg = RGB(235, 238, 245);
    int y = lh / 4, pad = lh / 3;
    if (held) {
        int d = lh / 2;
        ovl_fill_ellipse(&c, pad, y + (lh - d) / 2, d, d, dot);
        int tl = pad * 2 + d; ovl_draw_text(&c, talk, -1, tl, y, (int)(w * 0.6f) - tl, lh, fh, 1, fg, OVL_LEFT | OVL_VCENTER | OVL_ELLIPSIS);
        if (voice_active && voice_mic_state > 0) {   /* the microphone's level: silent here = wrong device (F8) */
            int x0 = (int)(w * 0.62f), x1 = w - pad, bh = lh / 3, by = y + (lh - bh) / 2;
            float lv = voice_mic_level; int fill = (int)((x1 - x0) * (lv > 0.0001f ? (1.0f + log10f(lv) / 3.0f) : 0));   /* -60..0 dB */
            if (fill < 0) fill = 0; if (fill > x1 - x0) fill = x1 - x0;
            ovl_fill_rect(&c, x0, by, x1 - x0, bh, RGB(60, 64, 74));
            ovl_fill_rect(&c, x0, by, fill, bh, lv > 0.9f ? RGB(230, 80, 60) : RGB(90, 200, 120));
        }
        y += lh;
    }
    if (show_micl) {
        ovl_draw_text(&c, micl, -1, pad, y, w - 2 * pad, lh, fh, 1, RGB(170, 175, 190), OVL_LEFT | OVL_VCENTER | OVL_ELLIPSIS);
        y += lh;
    }
    if (show_vol) {
        int v = audio_volume_pct(); uint16_t t[32]; u16f(t, 32, "Volume %d%%", v);
        ovl_draw_text(&c, t, -1, pad, y, (int)(w * 0.48f) - pad, lh, fh, 1, fg, OVL_LEFT | OVL_VCENTER);
        int x0 = (int)(w * 0.5f), x1 = w - pad, seg = (x1 - x0) / 10, bh = lh / 3, by = y + (lh - bh) / 2;
        for (int i = 0; i < 10; i++) ovl_fill_rect(&c, x0 + i * seg, by, seg - 2, bh, i < v / 10 ? RGB(90, 200, 120) : RGB(60, 64, 74));
        y += lh;
    }
    for (int i = 0; i < nnotes; i++) {   /* friend notices: a blue dot and the text */
        int d = lh / 3;
        ovl_fill_ellipse(&c, pad, y + (lh - d) / 2, d, d, RGB(70, 150, 240));
        int tl = pad * 2 + d; ovl_draw_text(&c, notes[i], -1, tl, y, w - pad - tl, lh, fh, 1, fg, OVL_LEFT | OVL_VCENTER | OVL_ELLIPSIS);
        y += lh;
    }
    if (!ovl_upload(&hud_o)) return 0;
    *ox = floorf(px + pw - (float)w - ph * 0.03f); *oy = floorf(py + ph * 0.03f);
    return 1;
}

/* A race announcement (host.c race_banner; rsx_d3d.c draw_banner): top centre for 3 s */
static int banner_prepare(float px, float py, float pw, float ph, float *ox, float *oy) {
    char name[64]; int left = 0, age = 0;
    if (!race_banner(name, sizeof name, &left, &age)) return 0;
    int h = (int)(ph * 0.10f); if (h < 40) h = 40;
    int w = h * 6;
    ovl_canvas c = ovl_begin(&ban_o, w, h);
    if (!c.px || !race_banner_paint(c.px, w, h, name, left) || !ovl_upload(&ban_o)) return 0;
    float slide = age < 200 ? (float)(200 - age) / 200.0f : 0.0f;
    *ox = floorf(px + (pw - (float)w) / 2); *oy = floorf(py + ph * 0.14f - slide * (float)h);
    return 1;
}

/* The speedometer (speedo.h): bottom left, beside the racer bar */
static int speedo_prepare(float px, float py, float pw, float ph, float *ox, float *oy) {
    int v; if (!speedo(&v)) return 0;
    int h = (int)(ph * 0.075f); if (h < 28) h = 28;
    int w = h * 26 / 10; ovl_canvas c = ovl_begin(&spd_o, w, h);
    if (!c.px || !speedo_paint(c.px, w, h, v) || !ovl_upload(&spd_o)) return 0;
    *ox = floorf(px + pw * 0.165f); *oy = floorf(py + ph * 0.87f);
    return 1;
}

/* ------------------------------------------------------------------ MNR_BBSHOT: the composed picture as bb_<flip>.bmp */
static int bbshot_wanted(long flip) {
    const char *e = getenv("MNR_BBSHOT");
    for (; e && *e; ) { char *end; long v = strtol(e, &end, 10); if (end == e) break; if (v == flip) return 1; e = *end == ',' ? end + 1 : end; }
    return 0;
}
static void bbshot_save(void) {   /* (after the composition pass; submits and waits) */
    VkBuffer b; VkDeviceSize n = (VkDeviceSize)comp.w * comp.h * 4;
    uint8_t *p = vk_readback_buf(0, n, &b);
    if (!p) return;
    vk_xfer();
    VkBufferImageCopy r = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {comp.w, comp.h, 1}};
    vkCmdCopyImageToBuffer(vk_cb, comp.img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &r);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(vk_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    vk_wrote();
    if (!vk_submit(1)) return;
    vk_readback_invalidate(0);
    uint32_t *px = malloc(n);
    if (!px) return;
    for (VkDeviceSize i = 0; i < (VkDeviceSize)comp.w * comp.h; i++) { uint32_t v; memcpy(&v, p + 4 * i, 4);   /* R,G,B,A -> B,G,R,255 */
        px[i] = 0xFF000000u | (v & 0xFF) << 16 | (v & 0xFF00) | (v >> 16 & 0xFF); }
    char nm[64]; snprintf(nm, sizeof nm, "bb_%ld.bmp", rsx_flips);
    bmp_save(nm, px, (int)comp.w, (int)comp.h);
    free(px);
    printf("[vk] %s: %ux%u\n", nm, comp.w, comp.h);
}

/* ------------------------------------------------------------------ F12: the game's picture as a PNG (host.c photo_save_rgba) */
static void photo_save_src(const vkimg_t *src, uint32_t w, uint32_t h) {   /* its sw x sh drawn area, without the overlays */
    int bgra = src->fmt == VK_FORMAT_B8G8R8A8_UNORM;
    if (src->fmt != VK_FORMAT_R8G8B8A8_UNORM && !bgra) { printf("[photo] the displayed picture is not one this can save\n"); return; }
    VkBuffer b; VkDeviceSize n = (VkDeviceSize)w * h * 4;
    uint8_t *p = vk_readback_buf(0, n, &b);
    if (!p) return;
    vk_xfer();
    VkBufferImageCopy r = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(vk_cb, src->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &r);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(vk_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    vk_wrote();
    if (!vk_submit(1)) return;
    vk_readback_invalidate(0);
    uint8_t *px = malloc(n);
    if (!px) return;
    for (VkDeviceSize i = 0; i < (VkDeviceSize)w * h; i++) {
        px[4 * i] = p[4 * i + (bgra ? 2 : 0)]; px[4 * i + 1] = p[4 * i + 1]; px[4 * i + 2] = p[4 * i + (bgra ? 0 : 2)]; px[4 * i + 3] = 255;
    }
    photo_save_rgba(px, w, h);
}

/* ------------------------------------------------------------------ the frame */
void vkp_present(const vkimg_t *src, uint32_t sw, uint32_t sh, double *blocked_ms) {
    uint32_t W = 0, H = 0;
    if (photo_png_req) { photo_png_req = 0; if (src && sw && sh) photo_save_src(src, sw, sh); }
    int win = vk_present_extent(&W, &H), shot = bbshot_wanted(rsx_flips);
    if (!win) {   /* no window (headless, minimised): composed only for a picture shot */
        if (!shot) { vk_submit(0); return; }   /* (the frame's work still goes to the GPU) */
        W = sw > 1280 ? sw : 1280; H = (uint32_t)(W / rsxc_aspect() + 0.5f);
    }
    if (!pres_init()) { vk_submit(0); return; }
    if (!comp.img || comp.w != W || comp.h != H) {
        vki_destroy(&comp);
        if (!vki_create(&comp, VK_FORMAT_R8G8B8A8_UNORM, W, H, 1, 1, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) { vk_submit(0); return; }
    }
    /* the 16:9 picture (MNR_ASPECT: wider) as large as fits, centred (black bars on other shapes of screen) */
    float vw = (float)W, vh = (float)H, ar = rsxc_aspect();
    if (vw > vh * ar) vw = vh * ar; else vh = vw / ar;
    float vx = ((float)W - vw) / 2, vy = ((float)H - vh) / 2;
    float ox = 0, oy = 0, hx = 0, hy = 0;
    int osk = ovl_init() && osk_prepare(vx, vy, vw, vh, &ox, &oy);   /* (uploads: before the pass) */
    int hud = ovl_init() && hud_prepare(vx, vy, vw, vh, &hx, &hy);
    float sx = 0, sy = 0; int spd = ovl_init() && speedo_prepare(vx, vy, vw, vh, &sx, &sy);
    float bx = 0, by = 0; int ban = ovl_init() && banner_prepare(vx, vy, vw, vh, &bx, &by);
    {   static int said; if (!said && !ovl_init()) { said = 1; printf("[vk] no font for the overlays (MNR_FONT=<.ttf>): the text entry and HUD are not drawn\n"); } }
    static const float full[4] = {0, 0, 1, 1};
    float sharp = 0; int up = src && rsxc_upscale((float)sw, (float)sh, vw, vh, &sharp) && up_ready(sw, sh);
    if (up) {   /* the upscale's first pass */
        VkRenderingAttachmentInfo ua = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ua.imageView = up_im.att; ua.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ua.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; ua.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ur = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, {sw, sh}}, 1, 0, 1, &ua, NULL, NULL};
        float uvr[4] = {0, 0, (float)sw / src->w, (float)sh / src->h}, px[4] = {1.0f / src->w, 1.0f / src->h, 0, 0};
        vk_pass_tag = VK_TAG_PRESENT;
        vk_render_begin(&ur);
        quad_on(&up_im, src, pipe_pre, smp_lin, 0, 0, (float)sw, (float)sh, uvr, px);
        vk_render_end();   /* (the next pass's begin has the barrier) */
    }
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = comp.att; ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ca.clearValue.color = (VkClearColorValue){{0, 0, 0, 1}};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, {W, H}}, 1, 0, 1, &ca, NULL, NULL};
    vk_pass_tag = VK_TAG_PRESENT;
    vk_render_begin(&ri);
    if (up) {
        float px[4] = {(float)sw, (float)sh, sharp, 0};
        quad(&up_im, pipe_up, smp_lin, vx, vy, vw, vh, full, px);
    } else if (src && sw && sh) {
        float uvr[4] = {0, 0, (float)sw / src->w, (float)sh / src->h}, px[4] = {1.0f / src->w, 1.0f / src->h, 0, 0};
        int fx = fxaa_on() && pipe_fxaa;
        quad(src, fx ? pipe_fxaa : pipe_pic, smp_lin, vx, vy, vw, vh, uvr, px);
    }
    if (osk) quad(&osk_o.im, pipe_ovl, smp_near, ox, oy, (float)osk_o.w, (float)osk_o.h, full, NULL);
    if (hud) quad(&hud_o.im, pipe_ovl, smp_near, hx, hy, (float)hud_o.w, (float)hud_o.h, full, NULL);
    if (spd) quad(&spd_o.im, pipe_ovl, smp_near, sx, sy, (float)spd_o.w, (float)spd_o.h, full, NULL);
    if (ban) quad(&ban_o.im, pipe_ovl, smp_near, bx, by, (float)ban_o.w, (float)ban_o.h, full, NULL);
    vk_render_end();
    if (shot) bbshot_save();
    if (!win || !vk_present(&comp, blocked_ms)) vk_submit(0);
}
#endif /* !_WIN32 */
