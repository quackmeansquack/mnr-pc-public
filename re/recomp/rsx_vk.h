/* Vulkan backend internals shared by rsx_vk.c (the RSX side: surfaces, textures, draws) and rsx_vk_dev.c (instance,
 * device, memory, command submission, streaming rings, SPIR-V compiles, swap chain). Linux only; RSX thread only unless
 * a function says otherwise. */
#pragma once
#ifndef _WIN32
#include <stdint.h>
#include <vulkan/vulkan.h>

/* ------------------------------------------------------------------ device (rsx_vk_dev.c) */
typedef struct {
    VkInstance inst; VkPhysicalDevice pd; VkDevice dev; VkQueue q; uint32_t qfam;
    VkPhysicalDeviceProperties props; VkPhysicalDeviceMemoryProperties mp;
    uint32_t api;                          /* the device's API version used (1.2 or 1.3) */
    int demote, mirror_once, aniso, precise_occ, maint5, depth_clamp, cache_ctl;   /* optional features enabled (cache_ctl: pipelineCreationCacheControl) */
    VkFormat d24;                          /* Z24S8 surfaces: D24_UNORM_S8_UINT, else D32_SFLOAT_S8_UINT */
    VkPipelineCache pcache;
    VkDescriptorSetLayout dsl; VkPipelineLayout pl;     /* RSX programs: bindings 0..5, 16..31 (push descriptors) */
    VkDescriptorSetLayout dsl1; VkPipelineLayout pl1;   /* internal blits: binding 0 = one texture, 64 bytes push constants */
    VkSurfaceKHR surface;                  /* VK_NULL_HANDLE: no window (headless) */
    /* entry points that are core 1.3 or extensions on 1.2 */
    PFN_vkCmdBeginRendering BeginRendering; PFN_vkCmdEndRendering EndRendering;
    PFN_vkCmdPushDescriptorSetKHR PushDescriptorSet;
    PFN_vkCmdSetCullMode SetCullMode; PFN_vkCmdSetFrontFace SetFrontFace;
    PFN_vkCmdSetDepthTestEnable SetDepthTestEnable; PFN_vkCmdSetDepthWriteEnable SetDepthWriteEnable;
    PFN_vkCmdSetDepthCompareOp SetDepthCompareOp; PFN_vkCmdSetStencilTestEnable SetStencilTestEnable;
    PFN_vkCmdSetStencilOp SetStencilOp;
} vkdev_t;
extern vkdev_t vk;
int vk_create(void *sdl_window, int headless);   /* 0 ok; logs why not */
int vk_format_has(VkFormat f, VkFormatFeatureFlags want);   /* optimal-tiling features */

/* ------------------------------------------------------------------ memory: blocks sub-allocated (maxMemoryAllocationCount) */
typedef struct { VkDeviceMemory mem; VkDeviceSize off, size; int blk; uint8_t *map; } vkmem_t;
int vkm_alloc(const VkMemoryRequirements *r, VkMemoryPropertyFlags want, VkMemoryPropertyFlags pref, vkmem_t *out);
void vkm_free(vkmem_t *m);   /* now (the caller knows the GPU is done with it); vk_defer_* for the deferred kind */

typedef struct { VkBuffer buf; vkmem_t mem; VkDeviceSize size; } vkbuf_t;
int vkb_create(vkbuf_t *b, VkDeviceSize size, VkBufferUsageFlags u, VkMemoryPropertyFlags want, VkMemoryPropertyFlags pref);
void vkb_destroy(vkbuf_t *b);   /* deferred until the GPU is done with the command buffers recorded so far */

typedef struct {
    VkImage img; VkImageView view;   /* view: what shaders sample (depth formats: the depth aspect only) */
    VkImageView att;                 /* attachment view (colour: = view; depth/stencil: both aspects) */
    VkImageView sview;               /* depth/stencil formats, sampled: the stencil aspect (else VK_NULL_HANDLE) */
    vkmem_t mem; VkFormat fmt; VkImageAspectFlags aspect;
    uint32_t w, h, d, levels, layers; VkImageViewType vtype;
} vkimg_t;
/* a 2D (d 1, layers 1), 3D (d > 1) or cube (layers 6) image in VK_IMAGE_LAYOUT_GENERAL (every image stays in it) */
int vki_create(vkimg_t *o, VkFormat f, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t layers, VkImageUsageFlags u);
void vki_destroy(vkimg_t *o);    /* deferred */

/* ------------------------------------------------------------------ command recording (rsx_vk_dev.c) */
extern VkCommandBuffer vk_cb;     /* the command buffer being recorded (always begun after vk_create) */
extern uint64_t vk_cb_serial;     /* its serial (state caches compare it: a new buffer starts with no state) */
extern int vk_rendering;          /* dynamic rendering active in vk_cb */
void vk_render_begin(const VkRenderingInfo *ri);
void vk_render_end(void);         /* end rendering if active */
void vk_xfer(void);               /* before a transfer/barrier-needing command: end rendering, full barrier if writes are pending */
void vk_wrote(void);              /* after writes outside rendering (transfers): the next vk_xfer / render begin barriers */
void vk_image_init(VkImage img, VkImageAspectFlags asp, uint32_t levels, uint32_t layers);   /* UNDEFINED -> GENERAL */
/* submit vk_cb and start the next one; wait: block until it finished. 0 on device loss. */
int vk_submit(int wait);
/* the backend's occlusion counting: called before a command buffer ends (stop counting) and after the next one began */
extern void (*vk_hook_end)(void), (*vk_hook_begin)(void);
void vk_wait_serial(uint64_t serial);   /* block until command buffer <serial> has finished (submitting it if current) */
int vk_serial_done(uint64_t serial);    /* 1 if command buffer <serial> has finished (polls, never waits) */
extern int vk_lost;                     /* device lost: the backend stops */
extern uint64_t vk_pass_tag;            /* MNR_VK_STATS: what the next render pass is (its GPU time is summed per tag) */
/* tags: w << 48 | h << 32 | rsx_fmt << 8 | kind (VK_TAG_*) | 1 with depth; or one of the special ones */
enum { VK_TAG_PASS = 0, VK_TAG_COPY_IN = 2, VK_TAG_WB = 4, VK_TAG_WB_BATCH = 6, VK_TAG_KIND = 6 };
#define VK_TAG_HEAD 0xFFFF000000000010ull   /* command buffer start .. first span */
#define VK_TAG_GAP  0xFFFF000000000020ull   /* between spans (untagged transfers, barriers) */
#define VK_TAG_TAIL 0xFFFF000000000030ull   /* last span .. command buffer end (untagged copies, the present blit) */
#define VK_TAG_PRESENT 0xFFFF000000000040ull   /* the picture composed for the window (rsx_vk_present.c) */
void vk_span_begin(uint64_t tag);       /* MNR_VK_STATS: time the commands recorded until vk_span_end (no nesting) */
void vk_span_end(void);
struct vk_pass_stat { uint64_t tag; double ms; long n; };
extern struct vk_pass_stat vk_pstat[64];
extern long vk_st_submits, vk_st_waits, vk_st_passes; extern double vk_st_wait_ms;   /* MNR_VK_STATS: submits, waits for the GPU, render passes */

/* ------------------------------------------------------------------ streaming rings (host-visible, persistently mapped)
 * Positions are absolute (offset = pos % size). Data at pos stays intact while head <= pos + size; a command buffer that
 * uses data allocated before it began must say so (vkr_ref), so the ring doesn't overwrite it while the GPU may read it. */
typedef struct { vkbuf_t b; uint64_t head, lo, last; uint32_t id; } vkring_t;
int vkr_init(vkring_t *r, VkDeviceSize size, VkBufferUsageFlags u, int device_local);
/* n bytes at an aligned offset (*off; r->last = its position); NULL if n doesn't fit the ring at all. May submit and
 * wait (ends rendering). */
uint8_t *vkr_alloc(vkring_t *r, uint32_t n, uint32_t align, VkDeviceSize *off);
static inline int vkr_intact(const vkring_t *r, uint64_t pos) { return r->head <= pos + r->b.size; }
static inline void vkr_ref(vkring_t *r, uint64_t pos) { if (pos < r->lo) r->lo = pos; }   /* the current command buffer reads pos */

/* ------------------------------------------------------------------ host-readable buffer for write-backs */
/* buffer <which> (0 single surfaces, 1 the frame sync's batch) of at least n bytes; growing it frees the old one at once,
 * so only call it when no copy into it is pending */
uint8_t *vk_readback_buf(int which, VkDeviceSize n, VkBuffer *buf);
void vk_readback_invalidate(int which); /* after the copies finished: make them visible to the CPU */

/* ------------------------------------------------------------------ SPIR-V (shaderc; any thread) */
/* compile GLSL (kind 0 vertex, 1 fragment, 2 compute) into SPIR-V via the disk cache (shadercache/<hash>.spv); malloc'd words.
 * cache_only: return NULL instead of compiling. *compiled: 1 if it really compiled (not a cache hit). */
uint32_t *vk_spirv(const char *src, int kind, size_t *bytes, int cache_only, int *compiled);
int vk_spirv_cached(const char *src, int kind);
VkShaderModule vk_module(const uint32_t *code, size_t bytes);
void vk_pcache_save(int force);         /* the pipeline cache to shadercache/vk_pipelines.bin (now and then) */

/* ------------------------------------------------------------------ presentation (rsx_vk_dev.c) */
/* the swap chain's size (re-created when the window's changed); 0: nothing to present into (no window, minimised) */
int vk_present_extent(uint32_t *w, uint32_t *h);
/* show src (GENERAL layout, the composed picture: rsx_vk_present.c) on the window, stretched to the swap chain's size if
 * it differs; submits the command buffer. 0 skipped (nothing submitted). */
int vk_present(const vkimg_t *src, double *blocked_ms);
/* presentation counters for the [vk] present log line (rsx_vk.c): acquire failures (and the last result), suboptimal, swap chain rebuilds */
extern volatile unsigned vk_pres_acq_fail, vk_pres_subopt, vk_pres_rebuild; extern volatile int vk_pres_acq_last;

/* ------------------------------------------------------------------ composition (rsx_vk_present.c) */
/* staging memory for uploads into images, recorded in the current command buffer (rsx_vk.c: the stream ring, or a
 * temporary buffer freed after it) */
uint8_t *vk_stage(uint32_t n, VkBuffer *buf, VkDeviceSize *off);
/* the frame onto the window: src's region sw x sh (GENERAL layout; NULL: black) scaled into the 16:9 picture (FXAA with
 * MNR_FXAA=1), then the text-entry and HUD overlays; MNR_BBSHOT saves it. Submits the command buffer (presented or not). */
void vkp_present(const vkimg_t *src, uint32_t sw, uint32_t sh, double *blocked_ms);
#endif
