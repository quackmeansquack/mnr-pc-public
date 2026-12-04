/* Runtime check of the emitted vertex fetch (big-endian formats, unaligned bases, strides, frequency dividers, the DRAW
 * UBO layout vs rsx_gpu_draw_cb_t) on a Vulkan device (lavapipe if present; not part of the game binary): the emitted VS's
 * declarations and fetch() with a compute main appended, compared with a C reference. Exit 0 = no mismatch.
 *   clang -O1 -g -w -fno-pie -I$T -Ire/recomp re/recomp/tools_glsl_vkfetch.c re/recomp/rsx_glsl.c re/recomp/rsx_shader.c \
 *         -lshaderc_shared -lvulkan -lm -o $T/glsl_vkfetch   ($T as in tools_glsl_selftest.c) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <vulkan/vulkan.h>
#include <shaderc/shaderc.h>
#include "runtime.h"
#include "rsx_glsl.h"
#include "rsx_gpu.h"
uint8_t *guest_mem;
int rsx_gpu_res_scaled(void) { return 0; }

static VkDevice dev; static VkPhysicalDevice pd; static uint32_t qfam;
static uint32_t findmem(uint32_t bits) {
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) return i;
    abort();
}
typedef struct { VkBuffer b; VkDeviceMemory m; void *p; size_t size; } buf_t;
static buf_t mk(size_t size, VkBufferUsageFlags u) {
    buf_t r = {0}; r.size = size;
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, size, u, VK_SHARING_MODE_EXCLUSIVE};
    vkCreateBuffer(dev, &ci, 0, &r.b);
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, r.b, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, findmem(mr.memoryTypeBits)};
    vkAllocateMemory(dev, &ai, 0, &r.m); vkBindBufferMemory(dev, r.b, r.m, 0); vkMapMemory(dev, r.m, 0, size, 0, &r.p);
    memset(r.p, 0, size);
    return r;
}
static uint32_t rs = 777; static uint32_t rnd(uint32_t n) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs % n; }
static float h2f(uint16_t h) { uint32_t e = h >> 10 & 31, m = h & 1023; float v; if (e == 31) v = m ? NAN : INFINITY; else if (e) v = ldexpf((float)(m | 1024), (int)e - 25); else v = ldexpf((float)m, -24); return h >> 15 ? -v : v; }

static uint8_t vbd[4096];
static uint32_t L8(int a) { return a >= 0 && a < (int)sizeof vbd ? vbd[a] : 0; }
static uint32_t L16(int a) { return L8(a) << 8 | L8(a + 1); }
static uint32_t L32(int a) { return L16(a) << 16 | L16(a + 2); }
static int sx16(uint32_t v) { return (int16_t)(uint16_t)v; }
static void ref_fetch(const rsx_gpu_draw_cb_t *dc, int i, uint32_t idx, float out[4]) {
    out[0] = out[1] = out[2] = 0; out[3] = 1;
    if (dc->afmt[i][3] == 0) { memcpy(out, dc->aconst[i], 16); return; }
    uint32_t fq = (uint32_t)dc->abase[i][1], vi = idx;
    if (fq > 1) vi = dc->abase[i][2] ? idx % fq : idx / fq;
    int a = dc->abase[i][0] + (int)(vi * dc->afmt[i][2]);
    uint32_t t = dc->afmt[i][0], sz = dc->afmt[i][1];
    if (t == 6) { uint32_t w = L32(a); out[0] = (float)((int)(w << 21) >> 21) / 1023.0f; out[1] = (float)((int)(w << 10) >> 21) / 1023.0f; out[2] = (float)((int)w >> 22) / 511.0f; return; }
    for (uint32_t k = 0; k < 4; k++) if (k < sz) {
        float x = 0;
        if (t == 1) { x = (float)sx16(L16(a + 2 * k)) / 32767.0f; if (x < -1) x = -1; }
        else if (t == 2) { uint32_t u = L32(a + 4 * k); memcpy(&x, &u, 4); }
        else if (t == 3) x = h2f(L16(a + 2 * k));
        else if (t == 4) x = (float)L8(a + k) / 255.0f;
        else if (t == 5) x = (float)sx16(L16(a + 2 * k));
        else if (t == 7) x = (float)L8(a + k);
        out[k] = x;
    }
}
static int same(float a, float b) { return (isnan(a) && isnan(b)) || a == b || fabsf(a - b) <= 1e-6f * fabsf(b); }

int main(void) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "t", 1, "t", 1, VK_API_VERSION_1_2};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &app};
    VkInstance inst; if (vkCreateInstance(&ici, 0, &inst)) { puts("no instance"); return 2; }
    uint32_t n = 0; vkEnumeratePhysicalDevices(inst, &n, 0); VkPhysicalDevice pds[8]; if (n > 8) n = 8; vkEnumeratePhysicalDevices(inst, &n, pds);
    pd = 0;
    for (uint32_t i = 0; i < n; i++) { VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(pds[i], &pr); printf("device %s type %d\n", pr.deviceName, pr.deviceType); if (!pd || pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) pd = pds[i]; }
    uint32_t nq = 8; VkQueueFamilyProperties qp[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    for (qfam = 0; qfam < nq; qfam++) if (qp[qfam].queueFlags & VK_QUEUE_COMPUTE_BIT) break;
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, qfam, 1, &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &qci};
    vkCreateDevice(pd, &dci, 0, &dev); VkQueue q; vkGetDeviceQueue(dev, qfam, 0, &q);

    /* the emitted vertex shader's head */
    static char src[1 << 20]; static uint32_t vp[512][4];
    memset(vp, 0, sizeof vp); vp[0][3] = 1;   /* a NOP with end */
    rsx_glsl_vp((const uint32_t (*)[4])vp, 0, src, sizeof src, NULL);
    char *cut = strstr(src, "layout(location = 0) out"); *cut = 0;
    strcat(src, "layout(std430, set = 0, binding = 6) buffer OUT { vec4 res[]; };\n"
                "layout(local_size_x = 1) in;\n"
                "void main() { uint g = gl_GlobalInvocationID.x; res[g] = fetch(g / 8u, g % 8u); }\n");
    shaderc_compiler_t sc = shaderc_compiler_initialize(); shaderc_compile_options_t so = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(so, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
    shaderc_compilation_result_t cr = shaderc_compile_into_spv(sc, src, strlen(src), shaderc_compute_shader, "f.comp", "main", so);
    if (shaderc_result_get_compilation_status(cr)) { puts(shaderc_result_get_error_message(cr)); return 2; }

    VkDescriptorSetLayoutBinding lb[5]; uint32_t bn[5] = {0, 1, 2, 3, 6}; VkDescriptorType bt[5] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    for (int i = 0; i < 5; i++) lb[i] = (VkDescriptorSetLayoutBinding){bn[i], bt[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, 0};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 5, lb}; VkDescriptorSetLayout dsl; vkCreateDescriptorSetLayout(dev, &dl, 0, &dsl);
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &dsl}; VkPipelineLayout pll; vkCreatePipelineLayout(dev, &pl, 0, &pll);
    VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, shaderc_result_get_length(cr), (const uint32_t *)shaderc_result_get_bytes(cr)}; VkShaderModule sm; vkCreateShaderModule(dev, &smi, 0, &sm);
    VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main"}, pll};
    VkPipeline pipe; if (vkCreateComputePipelines(dev, 0, 1, &cpi, 0, &pipe)) { puts("pipeline failed"); return 2; }

    buf_t bvp = mk(468 * 16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT), bdr = mk(sizeof(rsx_gpu_draw_cb_t), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT),
          bvb = mk(sizeof vbd, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT), bel = mk(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT), bout = mk(128 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3}};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 1, 2, ps}; VkDescriptorPool dp; vkCreateDescriptorPool(dev, &dpi, 0, &dp);
    VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, dp, 1, &dsl}; VkDescriptorSet ds; vkAllocateDescriptorSets(dev, &dai, &ds);
    buf_t *bs[5] = {&bvp, &bdr, &bvb, &bel, &bout}; VkDescriptorBufferInfo bi[5]; VkWriteDescriptorSet wr[5];
    for (int i = 0; i < 5; i++) { bi[i] = (VkDescriptorBufferInfo){bs[i]->b, 0, VK_WHOLE_SIZE}; wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, ds, bn[i], 0, 1, bt[i], 0, &bi[i]}; }
    vkUpdateDescriptorSets(dev, 5, wr, 0, 0);
    VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, 0, qfam}; VkCommandPool cp; vkCreateCommandPool(dev, &cpci, 0, &cp);
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1}; VkCommandBuffer cb; vkAllocateCommandBuffers(dev, &cai, &cb);

    int bad = 0, total = 0;
    for (int round = 0; round < 20; round++) {
        for (size_t i = 0; i < sizeof vbd; i++) vbd[i] = rnd(256);
        if (round & 1) for (size_t i = 0; i < sizeof vbd; i += 2) { uint16_t h = rnd(0x7800) | (rnd(2) << 15); vbd[i] = h >> 8; vbd[i + 1] = h; }   /* sane halves */
        memcpy(bvb.p, vbd, sizeof vbd);
        rsx_gpu_draw_cb_t dc; memset(&dc, 0, sizeof dc);
        for (int i = 0; i < 16; i++) {
            dc.afmt[i][0] = rnd(8); dc.afmt[i][1] = 1 + rnd(4); dc.afmt[i][2] = 1 + rnd(20); dc.afmt[i][3] = rnd(8) != 0;
            dc.abase[i][0] = rnd(300); dc.abase[i][1] = rnd(4); dc.abase[i][2] = rnd(2);
            for (int k = 0; k < 4; k++) dc.aconst[i][k] = (float)rnd(100) / 3.0f;
        }
        memcpy(bdr.p, &dc, sizeof dc);
        VkCommandBufferBeginInfo bgi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vkBeginCommandBuffer(cb, &bgi); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pll, 0, 1, &ds, 0, 0); vkCmdDispatch(cb, 128, 1, 1); vkEndCommandBuffer(cb);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, 0, 0, 0, 0, 1, &cb}; vkQueueSubmit(q, 1, &si, 0); vkQueueWaitIdle(q); vkResetCommandBuffer(cb, 0);
        const float *res = bout.p;
        for (int g = 0; g < 128; g++) {
            float e[4]; ref_fetch(&dc, g / 8, g % 8, e); total++;
            int ok = 1; for (int k = 0; k < 4; k++) if (!same(res[4 * g + k], e[k])) ok = 0;
            if (!ok && bad++ < 10) printf("MISMATCH attr %d idx %d type %u size %u stride %u base %d fq %d/%d: got %g %g %g %g want %g %g %g %g\n", g / 8, g % 8, dc.afmt[g / 8][0], dc.afmt[g / 8][1], dc.afmt[g / 8][2], dc.abase[g / 8][0], dc.abase[g / 8][1], dc.abase[g / 8][2], res[4 * g], res[4 * g + 1], res[4 * g + 2], res[4 * g + 3], e[0], e[1], e[2], e[3]);
        }
    }
    printf("vertex fetch: %d cases, %d mismatches\n", total, bad);
    return bad != 0;
}
