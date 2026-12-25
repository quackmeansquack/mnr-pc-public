/* Linux only; Windows: rsx_d3d.c */
#ifndef _WIN32
/* Vulkan backend, device half (rsx_vk.h): instance and device, the memory sub-allocator, command buffers and their
 * submission (a few in flight, each with a fence; objects freed when the GPU is done with them), the streaming rings,
 * the write-back buffer, SPIR-V compiles with a disk cache, the pipeline cache file and the swap chain.
 *
 * Synchronisation is deliberately coarse: every image lives in VK_IMAGE_LAYOUT_GENERAL, and one global memory barrier
 * (all commands -> all commands) goes between a render pass or transfer that wrote and the next render pass or transfer.
 * Within a render pass the draws only depend on each other through attachments (rasterization order).
 *
 * MNR_VK_DEVICE=<index or name part>: which GPU (default: the first discrete one); MNR_VK_VALIDATE=1: the Khronos
 * validation layer, its messages on stdout ([vk] validation ...). Presentation: mailbox when the surface has it, else FIFO
 * (MNR_VK_FIFO=1: FIFO). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <shaderc/shaderc.h>
#include "plat.h"
#include "runtime.h"
#include "rsx_gpu.h"
#include "rsx_vk.h"

vkdev_t vk;
static SDL_Window *vk_win;

/* ------------------------------------------------------------------ validation messages */
static volatile long vk_msgs;
static VKAPI_ATTR VkBool32 VKAPI_CALL dbg_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                             const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type; (void)user;
    long n = PLAT_ATOMIC_INC(&vk_msgs);
    if (n <= 400) printf("[vk] validation %s: %s\n", sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "ERROR" : "warning", d->pMessage);
    else if (n == 401) printf("[vk] validation: more messages not shown\n");
    return VK_FALSE;
}

int vk_format_has(VkFormat f, VkFormatFeatureFlags want) {   /* (asked per draw: the core formats' answers are kept) */
    static VkFormatFeatureFlags known[200]; static uint8_t have[200];
    if ((unsigned)f < 200 && have[f]) return (known[f] & want) == want;
    VkFormatProperties p; vkGetPhysicalDeviceFormatProperties(vk.pd, f, &p);
    if ((unsigned)f < 200) { known[f] = p.optimalTilingFeatures; have[f] = 1; }
    return (p.optimalTilingFeatures & want) == want;
}

/* ------------------------------------------------------------------ memory */
#define BLK_SIZE (128ull << 20)
typedef struct { VkDeviceSize off, size; } frange_t;
typedef struct { VkDeviceMemory mem; uint32_t type; VkDeviceSize size; uint8_t *map; frange_t *fr; int nfr, capfr; int dedicated; } blk_t;
static blk_t *blks; static int nblk;
static VkDeviceSize gran;
static int mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < vk.mp.memoryTypeCount; i++)
        if ((bits >> i & 1) && (vk.mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}
static int blk_new(uint32_t type, VkDeviceSize size, int dedicated) {
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, size, type};
    VkDeviceMemory m;
    if (vkAllocateMemory(vk.dev, &ai, NULL, &m) != VK_SUCCESS) return -1;
    int i;
    for (i = 0; i < nblk; i++) if (!blks[i].mem) break;
    if (i == nblk) { blks = realloc(blks, sizeof *blks * (size_t)(nblk + 1)); nblk++; }
    blk_t *b = &blks[i]; memset(b, 0, sizeof *b);
    b->mem = m; b->type = type; b->size = size; b->dedicated = dedicated;
    if (vk.mp.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) vkMapMemory(vk.dev, m, 0, VK_WHOLE_SIZE, 0, (void **)&b->map);
    if (!dedicated) { b->capfr = 16; b->fr = malloc(sizeof *b->fr * 16); b->nfr = 1; b->fr[0].off = 0; b->fr[0].size = size; }
    return i;
}
static int blk_take(blk_t *b, VkDeviceSize size, VkDeviceSize al, VkDeviceSize *off) {
    for (int k = 0; k < b->nfr; k++) {
        frange_t f = b->fr[k];
        VkDeviceSize a = (f.off + al - 1) / al * al;
        if (a + size > f.off + f.size) continue;
        VkDeviceSize tail = f.off + f.size - (a + size);
        if (a > f.off) {   /* the gap before stays free */
            b->fr[k].size = a - f.off;
            if (tail) {
                if (b->nfr == b->capfr) { b->capfr *= 2; b->fr = realloc(b->fr, sizeof *b->fr * (size_t)b->capfr); }
                memmove(&b->fr[k + 2], &b->fr[k + 1], sizeof *b->fr * (size_t)(b->nfr - k - 1)); b->nfr++;
                b->fr[k + 1].off = a + size; b->fr[k + 1].size = tail;
            }
        } else if (tail) { b->fr[k].off = a + size; b->fr[k].size = tail; }
        else { memmove(&b->fr[k], &b->fr[k + 1], sizeof *b->fr * (size_t)(b->nfr - k - 1)); b->nfr--; }
        *off = a; return 1;
    }
    return 0;
}
int vkm_alloc(const VkMemoryRequirements *r, VkMemoryPropertyFlags want, VkMemoryPropertyFlags pref, vkmem_t *out) {
    memset(out, 0, sizeof *out);
    int types[2] = {mem_type(r->memoryTypeBits, want | pref), mem_type(r->memoryTypeBits, want)};
    VkDeviceSize al = r->alignment > gran ? r->alignment : gran, size = (r->size + gran - 1) / gran * gran;
    for (int t = 0; t < 2; t++) {
        int type = types[t]; if (type < 0 || (t == 1 && type == types[0])) continue;
        if (size > BLK_SIZE / 2) {   /* big: its own allocation */
            int i = blk_new((uint32_t)type, size, 1);
            if (i < 0) continue;
            out->mem = blks[i].mem; out->off = 0; out->size = size; out->blk = i; out->map = blks[i].map; return 1;
        }
        for (int pass = 0; pass < 2; pass++) {
            for (int i = 0; i < nblk; i++) {
                blk_t *b = &blks[i]; VkDeviceSize off;
                if (!b->mem || b->dedicated || b->type != (uint32_t)type) continue;
                if (blk_take(b, size, al, &off)) { out->mem = b->mem; out->off = off; out->size = size; out->blk = i; out->map = b->map ? b->map + off : NULL; return 1; }
            }
            if (pass || blk_new((uint32_t)type, BLK_SIZE, 0) < 0) break;
        }
    }
    return 0;
}
void vkm_free(vkmem_t *m) {
    if (!m->mem) return;
    blk_t *b = &blks[m->blk];
    if (b->dedicated) { vkFreeMemory(vk.dev, b->mem, NULL); memset(b, 0, sizeof *b); memset(m, 0, sizeof *m); return; }
    int k = 0; while (k < b->nfr && b->fr[k].off < m->off) k++;
    if (b->nfr == b->capfr) { b->capfr *= 2; b->fr = realloc(b->fr, sizeof *b->fr * (size_t)b->capfr); }
    memmove(&b->fr[k + 1], &b->fr[k], sizeof *b->fr * (size_t)(b->nfr - k)); b->nfr++;
    b->fr[k].off = m->off; b->fr[k].size = m->size;
    if (k + 1 < b->nfr && b->fr[k].off + b->fr[k].size == b->fr[k + 1].off) {   /* merge with the next */
        b->fr[k].size += b->fr[k + 1].size; memmove(&b->fr[k + 1], &b->fr[k + 2], sizeof *b->fr * (size_t)(b->nfr - k - 2)); b->nfr--; }
    if (k > 0 && b->fr[k - 1].off + b->fr[k - 1].size == b->fr[k].off) {          /* and the previous */
        b->fr[k - 1].size += b->fr[k].size; memmove(&b->fr[k], &b->fr[k + 1], sizeof *b->fr * (size_t)(b->nfr - k - 1)); b->nfr--; }
    memset(m, 0, sizeof *m);
}

/* ------------------------------------------------------------------ command buffers */
#define NSLOT 4
enum { D_IMAGE, D_VIEW, D_BUFFER, D_MEM };
typedef struct { int kind; uint64_t h; vkmem_t m; } defer_t;
typedef struct {
    VkCommandPool pool; VkCommandBuffer cb; VkFence fence; int busy; uint64_t serial;
    uint64_t ring_lo[4]; defer_t *df; int ndf, capdf;
} slot_t;
static slot_t slots[NSLOT]; static int cur;
static VkQueryPool tsq; static double ts_ms;   /* GPU timestamps: each command buffer's start and end */
/* MNR_VK_STATS: GPU time per render pass, grouped by the backend's tag (vk_pass_tag) */
#define PQ 512
static VkQueryPool pq; static int pq_n[NSLOT]; static uint64_t pq_tag[NSLOT][PQ];
uint64_t vk_pass_tag; struct vk_pass_stat vk_pstat[64];
static void pstat_add(uint64_t tag, double ms) {
    for (int i = 0; i < 64; i++) if (vk_pstat[i].tag == tag || !vk_pstat[i].n) { vk_pstat[i].tag = tag; vk_pstat[i].ms += ms; vk_pstat[i].n++; return; }
}
static vkring_t *rings[4]; static int nrings;
VkCommandBuffer vk_cb; uint64_t vk_cb_serial; int vk_rendering, vk_lost;
static uint64_t serial_next = 1, serial_done;
static int pending_wr;
long vk_st_submits, vk_st_waits, vk_st_passes; double vk_st_wait_ms;   /* MNR_VK_STATS */
static VkSemaphore sem_acq[NSLOT];
void (*vk_hook_end)(void), (*vk_hook_begin)(void);

static void defer(int kind, uint64_t h, const vkmem_t *m) {
    slot_t *s = &slots[cur];
    if (s->ndf == s->capdf) { s->capdf = s->capdf ? s->capdf * 2 : 64; s->df = realloc(s->df, sizeof *s->df * (size_t)s->capdf); }
    defer_t *d = &s->df[s->ndf++]; d->kind = kind; d->h = h; if (m) d->m = *m; else memset(&d->m, 0, sizeof d->m);
}
static void slot_retire(slot_t *s) {   /* the GPU finished it */
    if (!s->busy) return;
    for (int i = 0; i < s->ndf; i++) {
        defer_t *d = &s->df[i];
        switch (d->kind) {
        case D_IMAGE: vkDestroyImage(vk.dev, (VkImage)d->h, NULL); break;
        case D_VIEW: vkDestroyImageView(vk.dev, (VkImageView)d->h, NULL); break;
        case D_BUFFER: vkDestroyBuffer(vk.dev, (VkBuffer)d->h, NULL); break;
        }
        vkm_free(&d->m);
    }
    s->ndf = 0;
    if (pq && pq_n[s - slots]) {   /* spans: [begin, end] per render pass / tagged transfer; the rest: gaps */
        int k = (int)(s - slots), n = pq_n[k]; uint64_t t[PQ * 2], tb[2];
        if (vkGetQueryPoolResults(vk.dev, pq, (uint32_t)k * PQ * 2, (uint32_t)n * 2, sizeof(uint64_t) * 2 * n, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            for (int i = 0; i < n; i++) {
                if (t[2 * i + 1] > t[2 * i]) pstat_add(pq_tag[k][i], (double)(t[2 * i + 1] - t[2 * i]) * ts_ms);
                if (i + 1 < n && t[2 * i + 2] > t[2 * i + 1]) pstat_add(VK_TAG_GAP, (double)(t[2 * i + 2] - t[2 * i + 1]) * ts_ms);
            }
            if (tsq && vkGetQueryPoolResults(vk.dev, tsq, (uint32_t)k * 2, 2, sizeof tb, tb, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                if (t[0] > tb[0]) pstat_add(VK_TAG_HEAD, (double)(t[0] - tb[0]) * ts_ms);
                if (tb[1] > t[2 * n - 1]) pstat_add(VK_TAG_TAIL, (double)(tb[1] - t[2 * n - 1]) * ts_ms);
            }
        }
        pq_n[k] = 0;
    }
    if (tsq) {   /* GPU time of this command buffer (rsx_gpu_gpu_ms) */
        uint64_t t[2];
        if (vkGetQueryPoolResults(vk.dev, tsq, (uint32_t)(s - slots) * 2, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] > t[0])
            rsx_gpu_gpu_ms += (double)(t[1] - t[0]) * ts_ms;
    }
    if (s->serial > serial_done) serial_done = s->serial;
    s->busy = 0;
}
static void slot_wait(slot_t *s) {
    if (!s->busy) return;
    static uint64_t limit_s;   /* MNR_VK_FENCE_TIMEOUT=<s>: longer than 10 s for software Vulkan under an emulator (QEMU tests) */
    if (!limit_s) { const char *e = getenv("MNR_VK_FENCE_TIMEOUT"); long v = e ? strtol(e, NULL, 10) : 0; limit_s = v > 0 ? (uint64_t)v : 10; }
    VkResult r = vkWaitForFences(vk.dev, 1, &s->fence, VK_TRUE, limit_s * 1000000000ull);
    if (r == VK_ERROR_DEVICE_LOST || r == VK_TIMEOUT) {
        if (!vk_lost) printf("[vk] GPU %s: the Vulkan backend stops\n", r == VK_TIMEOUT ? "hung (fence wait over the limit, MNR_VK_FENCE_TIMEOUT, 10 s by default)" : "device lost");
        vk_lost = 1;
    }
    slot_retire(s);
}
static void poll_slots(void) {
    for (int i = 0; i < NSLOT; i++) if (slots[i].busy && vkGetFenceStatus(vk.dev, slots[i].fence) == VK_SUCCESS) slot_retire(&slots[i]);
}
static void cmd_begin(void) {
    slot_t *s = &slots[cur];
    slot_wait(s);
    vkResetCommandPool(vk.dev, s->pool, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(s->cb, &bi);
    s->serial = serial_next++;
    for (int r = 0; r < nrings; r++) rings[r]->lo = rings[r]->head;
    if (tsq) { vkCmdResetQueryPool(s->cb, tsq, (uint32_t)cur * 2, 2); vkCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, tsq, (uint32_t)cur * 2); }
    vk_cb = s->cb; vk_cb_serial = s->serial; vk_rendering = 0; pending_wr = 1;   /* (earlier submissions' writes) */
    if (vk_hook_begin) vk_hook_begin();
}
static int submit_ex(int wait, VkSemaphore wsem, VkPipelineStageFlags wstage, VkSemaphore ssem) {
    vk_render_end();
    if (vk_hook_end) vk_hook_end();
    vk_span_end();
    slot_t *s = &slots[cur];
    if (tsq) vkCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, tsq, (uint32_t)cur * 2 + 1);
    vkEndCommandBuffer(s->cb);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, wsem ? 1 : 0, &wsem, &wstage, 1, &s->cb, ssem ? 1 : 0, &ssem};
    vkResetFences(vk.dev, 1, &s->fence);
    VkResult r = vkQueueSubmit(vk.q, 1, &si, s->fence);
    if (r != VK_SUCCESS) { if (!vk_lost) printf("[vk] vkQueueSubmit failed (%d): the Vulkan backend stops\n", (int)r); vk_lost = 1; }
    for (int i = 0; i < nrings; i++) s->ring_lo[i] = rings[i]->lo;
    s->busy = 1; vk_st_submits++;
    if (wait) { double t0 = plat_seconds(); slot_wait(s); vk_st_waits++; vk_st_wait_ms += (plat_seconds() - t0) * 1000; }
    cur = (cur + 1) % NSLOT;
    cmd_begin();
    poll_slots();
    return !vk_lost;
}
int vk_submit(int wait) { return submit_ex(wait, VK_NULL_HANDLE, 0, VK_NULL_HANDLE); }
int vk_serial_done(uint64_t serial) {
    if (serial >= vk_cb_serial) return 0;
    if (serial <= serial_done) return 1;
    poll_slots();
    return serial <= serial_done;
}
void vk_wait_serial(uint64_t serial) {
    if (serial >= vk_cb_serial) vk_submit(1);
    for (int i = 0; i < NSLOT && serial > serial_done && !vk_lost; i++) {   /* oldest first */
        slot_t *o = NULL;
        for (int k = 0; k < NSLOT; k++) if (slots[k].busy && (!o || slots[k].serial < o->serial)) o = &slots[k];
        if (!o) break;
        slot_wait(o);
    }
}
/* MNR_VK_STATS spans. Both ends are bottom-of-pipe timestamps (written once everything before has finished), so a span
 * is the GPU time of the commands inside it, not time spent waiting for earlier work. */
static int span_open = -1;
void vk_span_begin(uint64_t tag) {
    if (!pq || pq_n[cur] >= PQ || span_open >= 0) return;
    int i = pq_n[cur];
    vkCmdResetQueryPool(vk_cb, pq, (uint32_t)(cur * PQ + i) * 2, 2);
    vkCmdWriteTimestamp(vk_cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pq, (uint32_t)(cur * PQ + i) * 2);
    pq_tag[cur][i] = tag; span_open = i;
}
void vk_span_end(void) {
    if (span_open < 0) return;
    vkCmdWriteTimestamp(vk_cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pq, (uint32_t)(cur * PQ + span_open) * 2 + 1);
    pq_n[cur]++; span_open = -1;
}
void vk_render_begin(const VkRenderingInfo *ri) {
    vk_render_end();
    if (pending_wr) {
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
        vkCmdPipelineBarrier(vk_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        pending_wr = 0;
    }
    vk_span_begin(vk_pass_tag);
    vk.BeginRendering(vk_cb, ri); vk_st_passes++;
    vk_rendering = 1;
}
void vk_render_end(void) {
    if (!vk_rendering) return;
    vk.EndRendering(vk_cb);
    vk_span_end();
    vk_rendering = 0; pending_wr = 1;
}
void vk_xfer(void) {
    vk_render_end();
    if (pending_wr) {
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
        vkCmdPipelineBarrier(vk_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        pending_wr = 0;
    }
}
void vk_wrote(void) { pending_wr = 1; }
void vk_image_init(VkImage img, VkImageAspectFlags asp, uint32_t levels, uint32_t layers) {
    vk_render_end();
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, {asp, 0, levels, 0, layers}};
    vkCmdPipelineBarrier(vk_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

/* ------------------------------------------------------------------ buffers and images */
int vkb_create(vkbuf_t *b, VkDeviceSize size, VkBufferUsageFlags u, VkMemoryPropertyFlags want, VkMemoryPropertyFlags pref) {
    memset(b, 0, sizeof *b);
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, u, VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(vk.dev, &ci, NULL, &b->buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(vk.dev, b->buf, &mr);
    if (!vkm_alloc(&mr, want, pref, &b->mem)) { vkDestroyBuffer(vk.dev, b->buf, NULL); b->buf = VK_NULL_HANDLE; return 0; }
    vkBindBufferMemory(vk.dev, b->buf, b->mem.mem, b->mem.off);
    b->size = size;
    return 1;
}
void vkb_destroy(vkbuf_t *b) {
    if (b->buf) defer(D_BUFFER, (uint64_t)b->buf, &b->mem);
    memset(b, 0, sizeof *b);
}
static VkImageAspectFlags fmt_aspect(VkFormat f) {
    switch (f) {
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_D32_SFLOAT: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT: case VK_FORMAT_D16_UNORM_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}
int vki_create(vkimg_t *o, VkFormat f, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t layers, VkImageUsageFlags u) {
    memset(o, 0, sizeof *o);
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, layers == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0, d > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
                            f, {w, h, d}, levels, layers, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, u, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    if (vkCreateImage(vk.dev, &ci, NULL, &o->img) != VK_SUCCESS) { o->img = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(vk.dev, o->img, &mr);
    if (!vkm_alloc(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &o->mem) && !vkm_alloc(&mr, 0, 0, &o->mem)) {
        vkDestroyImage(vk.dev, o->img, NULL); o->img = VK_NULL_HANDLE; return 0; }
    vkBindImageMemory(vk.dev, o->img, o->mem.mem, o->mem.off);
    o->fmt = f; o->w = w; o->h = h; o->d = d; o->levels = levels; o->layers = layers; o->aspect = fmt_aspect(f);
    o->vtype = layers == 6 ? VK_IMAGE_VIEW_TYPE_CUBE : d > 1 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, o->img, o->vtype, f, {0}, {o->aspect, 0, levels, 0, layers}};
    if (o->aspect != VK_IMAGE_ASPECT_COLOR_BIT) vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;   /* sampled: depth */
    vkCreateImageView(vk.dev, &vi, NULL, &o->view);
    if (o->aspect != VK_IMAGE_ASPECT_COLOR_BIT && (u & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
        vi.subresourceRange.aspectMask = o->aspect; vkCreateImageView(vk.dev, &vi, NULL, &o->att);
    } else o->att = o->view;
    if ((o->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) && (u & VK_IMAGE_USAGE_SAMPLED_BIT)) {   /* (the write-back shader reads it) */
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; vkCreateImageView(vk.dev, &vi, NULL, &o->sview);
    }
    vk_image_init(o->img, o->aspect, levels, layers);
    return 1;
}
void vki_destroy(vkimg_t *o) {
    if (!o->img) return;
    if (o->att && o->att != o->view) defer(D_VIEW, (uint64_t)o->att, NULL);
    if (o->sview) defer(D_VIEW, (uint64_t)o->sview, NULL);
    if (o->view) defer(D_VIEW, (uint64_t)o->view, NULL);
    defer(D_IMAGE, (uint64_t)o->img, &o->mem);
    memset(o, 0, sizeof *o);
}

/* ------------------------------------------------------------------ rings */
int vkr_init(vkring_t *r, VkDeviceSize size, VkBufferUsageFlags u, int device_local) {
    memset(r, 0, sizeof *r);
    VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!vkb_create(&r->b, size, u, hv, device_local ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : 0)) return 0;
    r->id = (uint32_t)nrings; rings[nrings++] = r;
    return 1;
}
static uint64_t ring_floor(const vkring_t *r) {   /* the oldest position the GPU (or the current command buffer) may still read */
    uint64_t f = r->lo;
    for (int k = 0; k < NSLOT; k++) if (slots[k].busy && slots[k].ring_lo[r->id] < f) f = slots[k].ring_lo[r->id];
    return f;
}
uint8_t *vkr_alloc(vkring_t *r, uint32_t n, uint32_t align, VkDeviceSize *off) {
    VkDeviceSize size = r->b.size;
    if (n > size / 2) return NULL;
    uint64_t p = (r->head + align - 1) / align * align;
    if (p % size + n > size) p = (p / size + 1) * size;   /* no room before the end: from the start */
    if (p + n - ring_floor(r) > size) {   /* still in use: wait for the oldest submissions, then the current one */
        poll_slots();
        for (int i = 0; i < NSLOT && p + n - ring_floor(r) > size; i++) {
            slot_t *o = NULL;
            for (int k = 0; k < NSLOT; k++) if (slots[k].busy && (!o || slots[k].serial < o->serial)) o = &slots[k];
            if (!o) break;
            slot_wait(o);
        }
        if (p + n - ring_floor(r) > size) vk_submit(1);
        if (p + n - ring_floor(r) > size) return NULL;
    }
    r->head = p + n; r->last = p;
    *off = p % size;
    return r->b.mem.map + *off;
}

/* ------------------------------------------------------------------ write-back buffer */
static vkbuf_t rbs[2]; static int rb_coherent[2];
uint8_t *vk_readback_buf(int which, VkDeviceSize n, VkBuffer *buf) {
    vkbuf_t *rb = &rbs[which];
    if (n > rb->size) {
        if (rb->buf) { vkDestroyBuffer(vk.dev, rb->buf, NULL); vkm_free(&rb->mem); memset(rb, 0, sizeof *rb); }
        VkDeviceSize sz = n < (16u << 20) ? (16u << 20) : (n + 0xFFFFF) & ~(VkDeviceSize)0xFFFFF;
        if (!vkb_create(rb, sz, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) return NULL;
        rb_coherent[which] = (vk.mp.memoryTypes[blks[rb->mem.blk].type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    }
    *buf = rb->buf;
    return rb->mem.map;
}
void vk_readback_invalidate(int which) {
    vkbuf_t *rb = &rbs[which];
    if (rb_coherent[which] || !rb->buf) return;
    VkMappedMemoryRange mr = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, rb->mem.mem, 0, VK_WHOLE_SIZE};
    VkDeviceSize at = vk.props.limits.nonCoherentAtomSize;
    if (!blks[rb->mem.blk].dedicated) { mr.offset = rb->mem.off / at * at; mr.size = (rb->mem.off + rb->mem.size - mr.offset + at - 1) / at * at;
        if (mr.offset + mr.size > blks[rb->mem.blk].size) mr.size = VK_WHOLE_SIZE; }
    vkInvalidateMappedMemoryRanges(vk.dev, 1, &mr);
}

/* ------------------------------------------------------------------ SPIR-V */
static void spv_path(const char *src, int kind, char *path, size_t cap) {
    const char *tag = kind == 2 ? "vkcs1" : kind ? "vkfs1" : "vkvs1";
    uint64_t h = rsxc_fnv(tag, strlen(tag), rsxc_fnv(src, strlen(src), RSXC_FNV_BASIS));
    snprintf(path, cap, "shadercache" PLAT_SEP_STR "%016llx.spv", (unsigned long long)h);
}
int vk_spirv_cached(const char *src, int kind) { char p[PLAT_PATH_MAX]; spv_path(src, kind, p, sizeof p); return plat_stat(p, NULL); }
uint32_t *vk_spirv(const char *src, int kind, size_t *bytes, int cache_only, int *compiled) {
    char path[PLAT_PATH_MAX]; spv_path(src, kind, path, sizeof path);
    if (compiled) *compiled = 0;
    FILE *f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        uint32_t *p = n > 0 && !(n & 3) ? malloc((size_t)n) : NULL;
        if (p && fread(p, 1, (size_t)n, f) == (size_t)n && p[0] == 0x07230203) { fclose(f); *bytes = (size_t)n; return p; }
        free(p); fclose(f);
    }
    if (cache_only) return NULL;
    static __thread shaderc_compiler_t sc; static __thread shaderc_compile_options_t so;   /* (one per thread: workers compile in parallel) */
    if (!sc) {
        sc = shaderc_compiler_initialize(); so = shaderc_compile_options_initialize();
        shaderc_compile_options_set_target_env(so, shaderc_target_env_vulkan, vk.api >= VK_API_VERSION_1_3 ? shaderc_env_version_vulkan_1_3 : shaderc_env_version_vulkan_1_2);
        shaderc_compile_options_set_optimization_level(so, shaderc_optimization_level_zero);   /* (the driver optimises) */
    }
    double t0 = plat_seconds();
    PLAT_ATOMIC_INC(&rsx_gpu_compiles); PLAT_ATOMIC_INC(&rsx_gpu_sh_compiles);
    shaderc_compilation_result_t r = shaderc_compile_into_spv(sc, src, strlen(src), kind == 2 ? shaderc_compute_shader : kind ? shaderc_fragment_shader : shaderc_vertex_shader, "rsx", "main", so);
    uint32_t *out = NULL;
    if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success) {
        static volatile long nfail; long k = PLAT_ATOMIC_INC(&nfail);
        char name[64]; snprintf(name, sizeof name, "vk_fail_%ld.txt", k - 1);
        FILE *o = fopen(name, "w");
        if (o) { fputs(src, o); fprintf(o, "\n/*\n%s\n*/\n", shaderc_result_get_error_message(r)); fclose(o); }
        if (k <= 5) printf("[vk] shader compile failed (%s): %.200s\n", name, shaderc_result_get_error_message(r));
    } else {
        *bytes = shaderc_result_get_length(r);
        out = malloc(*bytes); memcpy(out, shaderc_result_get_bytes(r), *bytes);
        plat_mkdir("shadercache");
        char tmp[PLAT_PATH_MAX + 16]; snprintf(tmp, sizeof tmp, "%s.%lu", path, (unsigned long)plat_thread_id());
        FILE *o = fopen(tmp, "wb");
        if (o) { fwrite(out, 1, *bytes, o); fclose(o); plat_rename(tmp, path); }
        if (compiled) *compiled = 1;
    }
    shaderc_result_release(r);
    PLAT_ATOMIC_ADD(&rsx_gpu_sh_compile_us, (long)((plat_seconds() - t0) * 1e6));
    return out;
}
VkShaderModule vk_module(const uint32_t *code, size_t bytes) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, bytes, code};
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(vk.dev, &ci, NULL, &m) != VK_SUCCESS) m = VK_NULL_HANDLE;
    return m;
}

/* ------------------------------------------------------------------ pipeline cache file */
#define PCACHE "shadercache" PLAT_SEP_STR "vk_pipelines.bin"
static size_t pcache_loaded;
static void pcache_load(void) {
    void *data = NULL; size_t n = 0;
    FILE *f = fopen(PCACHE, "rb");
    if (f) {
        fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
        if (len > 32 && (data = malloc((size_t)len)) && fread(data, 1, (size_t)len, f) == (size_t)len) n = (size_t)len;
        fclose(f);
        /* header: length, version, vendor, device, UUID: only this driver's own data */
        uint32_t hd[4]; if (n) memcpy(hd, data, 16);
        if (n && (hd[2] != vk.props.vendorID || hd[3] != vk.props.deviceID || memcmp((uint8_t *)data + 16, vk.props.pipelineCacheUUID, VK_UUID_SIZE))) n = 0;
    }
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, NULL, 0, n, n ? data : NULL};
    if (vkCreatePipelineCache(vk.dev, &ci, NULL, &vk.pcache) != VK_SUCCESS) { ci.initialDataSize = 0; ci.pInitialData = NULL; vkCreatePipelineCache(vk.dev, &ci, NULL, &vk.pcache); }
    pcache_loaded = n;
    free(data);
}
void vk_pcache_save(int force) {
    static double last; double now = plat_seconds();
    if (!vk.pcache || (!force && now - last < 15)) return;
    last = now;
    size_t n = 0;
    if (vkGetPipelineCacheData(vk.dev, vk.pcache, &n, NULL) != VK_SUCCESS || !n || n == pcache_loaded) return;
    void *d = malloc(n);
    if (d && vkGetPipelineCacheData(vk.dev, vk.pcache, &n, d) == VK_SUCCESS) {
        plat_mkdir("shadercache");
        FILE *f = fopen(PCACHE ".tmp", "wb");
        if (f) { int ok = fwrite(d, 1, n, f) == n; fclose(f); if (ok && plat_rename(PCACHE ".tmp", PCACHE)) pcache_loaded = n; }
    }
    free(d);
}

/* ------------------------------------------------------------------ swap chain */
static VkSwapchainKHR sc; static VkImage sc_img[8]; static VkSemaphore sem_done[8]; static uint32_t sc_n, sc_w, sc_h;
static VkFormat sc_fmt; static int sc_dirty = 1, sc_linear;
volatile unsigned vk_pres_acq_fail, vk_pres_subopt, vk_pres_rebuild; volatile int vk_pres_acq_last;
static int sc_create(uint32_t w, uint32_t h) {
    vk_pres_rebuild++;
    vkDeviceWaitIdle(vk.dev);
    for (int i = 0; i < NSLOT; i++) if (slots[i].busy) slot_retire(&slots[i]);
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.pd, vk.surface, &caps) != VK_SUCCESS) return 0;
    if (caps.currentExtent.width != 0xFFFFFFFFu) { w = caps.currentExtent.width; h = caps.currentExtent.height; }
    if (w < caps.minImageExtent.width) w = caps.minImageExtent.width; if (w > caps.maxImageExtent.width) w = caps.maxImageExtent.width;
    if (h < caps.minImageExtent.height) h = caps.minImageExtent.height; if (h > caps.maxImageExtent.height) h = caps.maxImageExtent.height;
    if (!w || !h) return 0;
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) { printf("[vk] the swap chain can't be a copy destination\n"); return 0; }
    uint32_t nf = 0; vkGetPhysicalDeviceSurfaceFormatsKHR(vk.pd, vk.surface, &nf, NULL);
    VkSurfaceFormatKHR fm[64]; if (nf > 64) nf = 64; vkGetPhysicalDeviceSurfaceFormatsKHR(vk.pd, vk.surface, &nf, fm);
    VkSurfaceFormatKHR pick = fm[0];   /* (sRGB colour space only: the others need VK_EXT_swapchain_colorspace) */
    for (uint32_t i = 0; i < nf; i++) if (fm[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { pick = fm[i]; break; }
    for (uint32_t i = 0; i < nf; i++) if (fm[i].format == VK_FORMAT_R8G8B8A8_UNORM && fm[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) pick = fm[i];
    for (uint32_t i = 0; i < nf; i++) if (fm[i].format == VK_FORMAT_B8G8R8A8_UNORM && fm[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) pick = fm[i];
    uint32_t npm = 0; VkPresentModeKHR pm[16]; vkGetPhysicalDeviceSurfacePresentModesKHR(vk.pd, vk.surface, &npm, NULL); if (npm > 16) npm = 16;
    vkGetPhysicalDeviceSurfacePresentModesKHR(vk.pd, vk.surface, &npm, pm);
    /* rsx.c paces the flips itself (30 fps); vsync only keeps the picture tear-free. Mailbox does that without blocking:
     * with FIFO (KDE Wayland, RTX 4090) presenting blocked the RSX thread ~18 ms a frame and the opening race ran at
     * 29.0 fps instead of 30.0. MNR_VK_FIFO=1: FIFO anyway; MNR_NO_VSYNC=1: mailbox, else immediate. */
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    const char *nv = getenv("MNR_NO_VSYNC"), *ff = getenv("MNR_VK_FIFO");
    if (nv && *nv == '1') for (uint32_t i = 0; i < npm; i++) if (pm[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = pm[i];
    if (!(ff && *ff == '1')) for (uint32_t i = 0; i < npm; i++) if (pm[i] == VK_PRESENT_MODE_MAILBOX_KHR) mode = pm[i];
    uint32_t nimg = caps.minImageCount + 1; if (caps.maxImageCount && nimg > caps.maxImageCount) nimg = caps.maxImageCount; if (nimg > 8) nimg = 8;
    VkCompositeAlphaFlagBitsKHR ca = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR :
                                     (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR : VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, vk.surface, nimg, pick.format, pick.colorSpace, {w, h}, 1,
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, caps.currentTransform, ca, mode, VK_TRUE, sc};
    VkSwapchainKHR nsc;
    VkResult r = vkCreateSwapchainKHR(vk.dev, &ci, NULL, &nsc);
    if (sc) vkDestroySwapchainKHR(vk.dev, sc, NULL);
    sc = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < sc_n; i++) { vkDestroySemaphore(vk.dev, sem_done[i], NULL); sem_done[i] = VK_NULL_HANDLE; }
    sc_n = 0;
    if (r != VK_SUCCESS) { printf("[vk] vkCreateSwapchainKHR failed (%d)\n", (int)r); return 0; }
    sc = nsc; sc_n = 8; vkGetSwapchainImagesKHR(vk.dev, sc, &sc_n, sc_img);
    VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < sc_n; i++) vkCreateSemaphore(vk.dev, &sci, NULL, &sem_done[i]);
    sc_w = w; sc_h = h; sc_fmt = pick.format; sc_dirty = 0;
    static int said; if (!said++) printf("[vk] swap chain %ux%u, %u images, format %d, %s\n", w, h, sc_n, (int)sc_fmt,
                                          mode == VK_PRESENT_MODE_FIFO_KHR ? "vsync" : mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : "immediate");
    return 1;
}
int vk_present_extent(uint32_t *w, uint32_t *h) {
    if (!vk.surface || vk_lost) return 0;
    int ww = 0, wh = 0;
    SDL_GetWindowSizeInPixels(vk_win, &ww, &wh);
    if (ww <= 0 || wh <= 0 || (SDL_GetWindowFlags(vk_win) & SDL_WINDOW_MINIMIZED)) return 0;
    if (sc_dirty || !sc || (uint32_t)ww != sc_w || (uint32_t)wh != sc_h) { if (!sc_create((uint32_t)ww, (uint32_t)wh)) { sc_dirty = 1; return 0; } }
    *w = sc_w; *h = sc_h;
    return 1;
}
int vk_present(const vkimg_t *src, double *blocked_ms) {
    if (!vk.surface || vk_lost || !sc || !src) return 0;
    vk_xfer();
    double t0 = plat_seconds();
    uint32_t idx;
    VkSemaphore acq = sem_acq[cur];
    VkResult r = vkAcquireNextImageKHR(vk.dev, sc, 500ull * 1000000ull, acq, VK_NULL_HANDLE, &idx);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { vk_pres_acq_fail++; vk_pres_acq_last = (int)r; }
    if (r == VK_ERROR_OUT_OF_DATE_KHR) { sc_dirty = 1; return 0; }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return 0;   /* (timeout: a hidden window) */
    if (r == VK_SUBOPTIMAL_KHR) { sc_dirty = 1; vk_pres_subopt++; }
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, sc_img[idx], all};
    vkCmdPipelineBarrier(vk_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    /* the composed picture (rsx_vk_present.c: letterboxed at the swap chain's size) onto the swap chain image */
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)src->w, (int32_t)src->h, 1}},
                      {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)sc_w, (int32_t)sc_h, 1}}};
    vkCmdBlitImage(vk_cb, src->img, VK_IMAGE_LAYOUT_GENERAL, sc_img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                   src->w == sc_w && src->h == sc_h ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = 0;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(vk_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    vk_wrote();
    VkSemaphore done = sem_done[idx];
    submit_ex(0, acq, VK_PIPELINE_STAGE_TRANSFER_BIT, done);
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &done, 1, &sc, &idx, NULL};
    r = vkQueuePresentKHR(vk.q, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) sc_dirty = 1;
    if (blocked_ms) *blocked_ms += (plat_seconds() - t0) * 1000.0;
    (void)sc_linear;
    return 1;
}

/* ------------------------------------------------------------------ instance and device */
static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1;
    return 0;
}
static PFN_vkVoidFunction dev_proc(const char *core, const char *ext) {
    PFN_vkVoidFunction f = vk.api >= VK_API_VERSION_1_3 ? vkGetDeviceProcAddr(vk.dev, core) : NULL;
    if (!f && ext) f = vkGetDeviceProcAddr(vk.dev, ext);
    return f;
}
#ifdef __APPLE__
static void make_surface_main(void *p) {   /* (vk_create: on the main thread, through SDL_RunOnMainThread) */
    struct mk { SDL_Window *w; int ok; } *m = p;
    m->ok = SDL_Vulkan_CreateSurface(m->w, vk.inst, NULL, &vk.surface);
}
#endif
int vk_create(void *window, int headless) {
    vk_win = window;
    int validate = 0; { const char *e = getenv("MNR_VK_VALIDATE"); validate = e && *e == '1'; }
    const char *iext[16]; uint32_t niext = 0;
    if (window && !headless) {
        Uint32 n = 0; const char *const *e = SDL_Vulkan_GetInstanceExtensions(&n);
        if (!e) { printf("[vk] SDL_Vulkan_GetInstanceExtensions: %s\n", SDL_GetError()); window = NULL; }
        for (Uint32 i = 0; e && i < n && niext < 12; i++) iext[niext++] = e[i];
    }
    uint32_t nie = 0; vkEnumerateInstanceExtensionProperties(NULL, &nie, NULL);
    VkExtensionProperties *ie = calloc(nie + 1, sizeof *ie); vkEnumerateInstanceExtensionProperties(NULL, &nie, ie);
    const char *layers[1]; uint32_t nlayers = 0;
    if (validate) {
        uint32_t nl = 0; vkEnumerateInstanceLayerProperties(&nl, NULL);
        VkLayerProperties *lp = calloc(nl + 1, sizeof *lp); vkEnumerateInstanceLayerProperties(&nl, lp);
        for (uint32_t i = 0; i < nl; i++) if (!strcmp(lp[i].layerName, "VK_LAYER_KHRONOS_validation")) layers[nlayers++] = "VK_LAYER_KHRONOS_validation";
        free(lp);
        if (!nlayers) printf("[vk] MNR_VK_VALIDATE: VK_LAYER_KHRONOS_validation is not installed\n");
        if (has_ext(ie, nie, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) iext[niext++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    }
    /* macOS: Vulkan runs on Metal through MoltenVK, a "portability" driver the loader lists only when asked to */
    int portability = has_ext(ie, nie, "VK_KHR_portability_enumeration");
    if (portability) iext[niext++] = "VK_KHR_portability_enumeration";
    free(ie);
    uint32_t iver = VK_API_VERSION_1_0; vkEnumerateInstanceVersion(&iver);
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "ModNation Racers", 1, "mnr-pc", 1, iver >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, portability ? 0x00000001 /* ENUMERATE_PORTABILITY_BIT_KHR */ : 0, &app, nlayers, layers, niext, iext};
    VkResult r = vkCreateInstance(&ici, NULL, &vk.inst);
    if (r != VK_SUCCESS) { printf("[vk] vkCreateInstance failed (%d)\n", (int)r); return -1; }
    if (validate && nlayers) {
        PFN_vkCreateDebugUtilsMessengerEXT f = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(vk.inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, NULL, 0,
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, dbg_cb, NULL};
        VkDebugUtilsMessengerEXT m;
        if (f) f(vk.inst, &mi, NULL, &m);
        printf("[vk] validation layer on\n");
    }
    if (window && !headless) {
#ifdef __APPLE__
        /* macOS: the surface is a Metal view added to the window, and AppKit views belong to the main thread; made from
         * this (the RSX) thread it was never shown (a black window). The main thread runs it between its events. */
        struct mk { SDL_Window *w; int ok; } m = {(SDL_Window *)window, 0};
        if (!SDL_RunOnMainThread(make_surface_main, &m, true)) m.ok = SDL_Vulkan_CreateSurface(m.w, vk.inst, NULL, &vk.surface);
        if (!m.ok) { printf("[vk] SDL_Vulkan_CreateSurface: %s\n", SDL_GetError()); vk.surface = VK_NULL_HANDLE; }
#else
        if (!SDL_Vulkan_CreateSurface((SDL_Window *)window, vk.inst, NULL, &vk.surface)) {
            printf("[vk] SDL_Vulkan_CreateSurface: %s\n", SDL_GetError()); vk.surface = VK_NULL_HANDLE; }
#endif
    }

    /* the GPU: MNR_VK_DEVICE (index or part of the name), else the first discrete one */
    uint32_t npd = 0; vkEnumeratePhysicalDevices(vk.inst, &npd, NULL);
    VkPhysicalDevice pds[16]; if (npd > 16) npd = 16; vkEnumeratePhysicalDevices(vk.inst, &npd, pds);
    const char *want = getenv("MNR_VK_DEVICE");
    int best = -1, best_score = -1;
    for (uint32_t i = 0; i < npd; i++) {
        VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pds[i], &p);
        printf("[vk] device %u: %s (Vulkan %u.%u)\n", i, p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion));
        if (p.apiVersion < VK_API_VERSION_1_2) continue;
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 4 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3 :
                    p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 2 : 1;
        if (want && *want) {
            char *end; long k = strtol(want, &end, 10);
            if (*end == 0) score = (long)i == k ? 100 : 0;
            else { char a[256], b[256]; snprintf(a, sizeof a, "%s", p.deviceName); snprintf(b, sizeof b, "%s", want); plat_strupr(a); plat_strupr(b); score = strstr(a, b) ? 100 : 0; }
        }
        if (score > best_score) { best_score = score; best = (int)i; }
    }
    if (best < 0 || best_score == 0) { printf("[vk] no usable Vulkan 1.2+ device%s\n", want ? " (MNR_VK_DEVICE matched none)" : ""); return -1; }
    vk.pd = pds[best];
    vkGetPhysicalDeviceProperties(vk.pd, &vk.props); vkGetPhysicalDeviceMemoryProperties(vk.pd, &vk.mp);
    vk.api = vk.props.apiVersion >= VK_API_VERSION_1_3 && iver >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2;
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(vk.pd, &nq, NULL);
    VkQueueFamilyProperties qp[32]; if (nq > 32) nq = 32; vkGetPhysicalDeviceQueueFamilyProperties(vk.pd, &nq, qp);
    vk.qfam = UINT32_MAX;
    for (uint32_t i = 0; i < nq; i++) {
        if (!(qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
        VkBool32 pres = 1; if (vk.surface) vkGetPhysicalDeviceSurfaceSupportKHR(vk.pd, i, vk.surface, &pres);
        if (pres) { vk.qfam = i; break; }
    }
    if (vk.qfam == UINT32_MAX) { printf("[vk] %s: no graphics queue that can present\n", vk.props.deviceName); return -1; }

    uint32_t nde = 0; vkEnumerateDeviceExtensionProperties(vk.pd, NULL, &nde, NULL);
    VkExtensionProperties *de = calloc(nde + 1, sizeof *de); vkEnumerateDeviceExtensionProperties(vk.pd, NULL, &nde, de);
    const char *dext[16]; uint32_t ndext = 0;
    int is13 = vk.api >= VK_API_VERSION_1_3;
    if (!has_ext(de, nde, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) { printf("[vk] %s lacks VK_KHR_push_descriptor\n", vk.props.deviceName); free(de); return -1; }
    dext[ndext++] = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    if (vk.surface) dext[ndext++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (has_ext(de, nde, "VK_KHR_portability_subset")) dext[ndext++] = "VK_KHR_portability_subset";   /* (MoltenVK: must be enabled when offered) */
    if (!is13) {
        if (!has_ext(de, nde, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) || !has_ext(de, nde, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME)) {
            printf("[vk] %s: Vulkan 1.2 without dynamic rendering / extended dynamic state\n", vk.props.deviceName); free(de); return -1; }
        dext[ndext++] = VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME; dext[ndext++] = VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME;
        if (has_ext(de, nde, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME)) dext[ndext++] = VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME;
    }
    /* features */
    VkPhysicalDeviceMaintenance5FeaturesKHR m5 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR};
    VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures dm = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES};
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceDynamicRenderingFeatures dr = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    int m5ok = has_ext(de, nde, VK_KHR_MAINTENANCE_5_EXTENSION_NAME), dmext = !is13 && has_ext(de, nde, VK_EXT_SHADER_DEMOTE_TO_HELPER_INVOCATION_EXTENSION_NAME);
    void **tail = &f2.pNext;
    *tail = &f12; tail = &f12.pNext;
    if (is13) { *tail = &f13; tail = &f13.pNext; } else { *tail = &dr; tail = &dr.pNext; *tail = &eds; tail = &eds.pNext; if (dmext) { *tail = &dm; tail = &dm.pNext; } }
    if (m5ok) { *tail = &m5; tail = &m5.pNext; }
    vkGetPhysicalDeviceFeatures2(vk.pd, &f2);
    if ((is13 && !f13.dynamicRendering) || (!is13 && (!dr.dynamicRendering || !eds.extendedDynamicState))) {
        printf("[vk] %s: dynamic rendering / extended dynamic state not supported\n", vk.props.deviceName); free(de); return -1; }
    VkPhysicalDeviceFeatures en = {0};
    en.samplerAnisotropy = f2.features.samplerAnisotropy; en.depthClamp = f2.features.depthClamp; en.occlusionQueryPrecise = f2.features.occlusionQueryPrecise;
    en.depthBiasClamp = f2.features.depthBiasClamp;
    vk.depth_clamp = en.depthClamp;
    vk.aniso = en.samplerAnisotropy; vk.precise_occ = en.occlusionQueryPrecise;
    vk.mirror_once = f12.samplerMirrorClampToEdge;
    VkPhysicalDeviceVulkan12Features e12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES}; e12.samplerMirrorClampToEdge = f12.samplerMirrorClampToEdge;
    VkPhysicalDeviceVulkan13Features e13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES}; e13.dynamicRendering = 1; e13.shaderDemoteToHelperInvocation = f13.shaderDemoteToHelperInvocation;
    VkPhysicalDeviceDynamicRenderingFeatures edr = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, NULL, 1};
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eeds = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, NULL, 1};
    VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures edm = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES, NULL, dm.shaderDemoteToHelperInvocation};
    VkPhysicalDeviceMaintenance5FeaturesKHR em5 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR, NULL, m5.maintenance5};
    VkPhysicalDeviceFeatures2 ef = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, NULL, en};
    tail = &ef.pNext; *tail = &e12; tail = &e12.pNext;
    if (is13) { *tail = &e13; tail = &e13.pNext; vk.demote = f13.shaderDemoteToHelperInvocation; e13.pipelineCreationCacheControl = f13.pipelineCreationCacheControl; vk.cache_ctl = f13.pipelineCreationCacheControl; }
    else { *tail = &edr; tail = &edr.pNext; *tail = &eeds; tail = &eeds.pNext; if (dmext && dm.shaderDemoteToHelperInvocation) { *tail = &edm; tail = &edm.pNext; dext[ndext++] = VK_EXT_SHADER_DEMOTE_TO_HELPER_INVOCATION_EXTENSION_NAME; vk.demote = 1; } }
    if (m5ok && m5.maintenance5) { *tail = &em5; tail = &em5.pNext; dext[ndext++] = VK_KHR_MAINTENANCE_5_EXTENSION_NAME; vk.maint5 = 1; }
    free(de);
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, vk.qfam, 1, &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &ef, 0, 1, &qci, 0, NULL, ndext, dext, NULL};
    r = vkCreateDevice(vk.pd, &dci, NULL, &vk.dev);
    if (r != VK_SUCCESS) { printf("[vk] vkCreateDevice failed (%d)\n", (int)r); return -1; }
    vkGetDeviceQueue(vk.dev, vk.qfam, 0, &vk.q);
    vk.BeginRendering = (PFN_vkCmdBeginRendering)dev_proc("vkCmdBeginRendering", "vkCmdBeginRenderingKHR");
    vk.EndRendering = (PFN_vkCmdEndRendering)dev_proc("vkCmdEndRendering", "vkCmdEndRenderingKHR");
    vk.PushDescriptorSet = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(vk.dev, "vkCmdPushDescriptorSetKHR");
    vk.SetCullMode = (PFN_vkCmdSetCullMode)dev_proc("vkCmdSetCullMode", "vkCmdSetCullModeEXT");
    vk.SetFrontFace = (PFN_vkCmdSetFrontFace)dev_proc("vkCmdSetFrontFace", "vkCmdSetFrontFaceEXT");
    vk.SetDepthTestEnable = (PFN_vkCmdSetDepthTestEnable)dev_proc("vkCmdSetDepthTestEnable", "vkCmdSetDepthTestEnableEXT");
    vk.SetDepthWriteEnable = (PFN_vkCmdSetDepthWriteEnable)dev_proc("vkCmdSetDepthWriteEnable", "vkCmdSetDepthWriteEnableEXT");
    vk.SetDepthCompareOp = (PFN_vkCmdSetDepthCompareOp)dev_proc("vkCmdSetDepthCompareOp", "vkCmdSetDepthCompareOpEXT");
    vk.SetStencilTestEnable = (PFN_vkCmdSetStencilTestEnable)dev_proc("vkCmdSetStencilTestEnable", "vkCmdSetStencilTestEnableEXT");
    vk.SetStencilOp = (PFN_vkCmdSetStencilOp)dev_proc("vkCmdSetStencilOp", "vkCmdSetStencilOpEXT");
    if (!vk.BeginRendering || !vk.EndRendering || !vk.PushDescriptorSet || !vk.SetCullMode || !vk.SetStencilOp) { printf("[vk] missing entry points\n"); return -1; }
    gran = vk.props.limits.bufferImageGranularity < 256 ? 256 : vk.props.limits.bufferImageGranularity;

    /* Z24S8: D24S8 when it can be rendered to and sampled, else D32S8 (depth converted on write-back / load) */
    VkFormatFeatureFlags dsf = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    vk.d24 = vk_format_has(VK_FORMAT_D24_UNORM_S8_UINT, dsf) ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;

    /* descriptor layouts: the RSX programs' (rsx_glsl.c's interface) and the internal blits' */
    VkDescriptorSetLayoutBinding lb[22]; int nb = 0;
    static const VkDescriptorType bt[6] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    for (int i = 0; i < 6; i++) if (i != 3) lb[nb++] = (VkDescriptorSetLayoutBinding){(uint32_t)i, bt[i], 1, i < 4 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    for (int u = 0; u < 16; u++) lb[nb++] = (VkDescriptorSetLayoutBinding){16u + (uint32_t)u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, (uint32_t)nb, lb};
    vkCreateDescriptorSetLayout(vk.dev, &dl, NULL, &vk.dsl);
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &vk.dsl};
    vkCreatePipelineLayout(vk.dev, &pl, NULL, &vk.pl);
    VkDescriptorSetLayoutBinding lb1 = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    dl.bindingCount = 1; dl.pBindings = &lb1;
    vkCreateDescriptorSetLayout(vk.dev, &dl, NULL, &vk.dsl1);
    VkPushConstantRange pcr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64};
    VkPipelineLayoutCreateInfo pl1 = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &vk.dsl1, 1, &pcr};
    vkCreatePipelineLayout(vk.dev, &pl1, NULL, &vk.pl1);
    pcache_load();

    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, vk.qfam};
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (int i = 0; i < NSLOT; i++) {
        vkCreateCommandPool(vk.dev, &cpi, NULL, &slots[i].pool);
        VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, slots[i].pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        vkAllocateCommandBuffers(vk.dev, &cai, &slots[i].cb);
        vkCreateFence(vk.dev, &fci, NULL, &slots[i].fence);
        vkCreateSemaphore(vk.dev, &sci, NULL, &sem_acq[i]);
    }
    {   uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(vk.pd, &nq, NULL);
        VkQueueFamilyProperties qf[32]; if (nq > 32) nq = 32; vkGetPhysicalDeviceQueueFamilyProperties(vk.pd, &nq, qf);
        if (qf[vk.qfam].timestampValidBits && vk.props.limits.timestampPeriod > 0) {
            VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, NSLOT * 2};
            if (vkCreateQueryPool(vk.dev, &qi, NULL, &tsq) != VK_SUCCESS) tsq = VK_NULL_HANDLE;
            ts_ms = vk.props.limits.timestampPeriod / 1e6;
            if (getenv("MNR_VK_STATS")) { qi.queryCount = NSLOT * PQ * 2; if (vkCreateQueryPool(vk.dev, &qi, NULL, &pq) != VK_SUCCESS) pq = VK_NULL_HANDLE; }
        } }
    cur = 0; cmd_begin();
    printf("[vk] Vulkan backend on %s (Vulkan %u.%u, driver 0x%x)%s%s\n", vk.props.deviceName, VK_API_VERSION_MAJOR(vk.api), VK_API_VERSION_MINOR(vk.api),
           vk.props.driverVersion, vk.surface ? "" : ", no window", vk.demote ? "" : ", no demote");
    {   uint64_t vram = 0; for (uint32_t i = 0; i < vk.mp.memoryHeapCount; i++) if (vk.mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT && vk.mp.memoryHeaps[i].size > vram) vram = vk.mp.memoryHeaps[i].size;
        printf("[sys] GPU %s, %u MB video memory\n", vk.props.deviceName, (unsigned)(vram >> 20)); }
    return 0;
}
#endif /* !_WIN32 */
