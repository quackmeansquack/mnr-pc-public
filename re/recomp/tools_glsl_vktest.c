/* Runtime check of the emitted GLSL on a Vulkan device (lavapipe if present; not part of the game binary): a VS + FS pair
 * drawn with the negative-height viewport into an 8x8 float target: window orientation, WPOS, gl_FrontFacing, dFdx/dFdy sign,
 * varyings, a texture with remap, shadow compare. Exit 0 = all ok.
 *   clang -O1 -g -w -fno-pie -I$T -Ire/recomp re/recomp/tools_glsl_vktest.c re/recomp/rsx_glsl.c re/recomp/rsx_glsltest.c \
 *         re/recomp/rsx_shader.c -lshaderc_shared -lvulkan -lm -o $T/glsl_vktest   ($T as in tools_glsl_selftest.c)
 *   VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json $T/glsl_vktest */
#define main selftest_main
#include "tools_glsl_selftest.c"
#undef main
#include <math.h>
#include <vulkan/vulkan.h>
#include <shaderc/shaderc.h>

static VkInstance inst; static VkDevice dev; static VkPhysicalDevice pd; static uint32_t qfam; static VkQueue q;
static uint32_t findmem(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    abort();
}
typedef struct { VkBuffer b; VkDeviceMemory m; void *p; } buf_t;
static buf_t mk(size_t size, VkBufferUsageFlags u) {
    buf_t r = {0};
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, size, u, VK_SHARING_MODE_EXCLUSIVE};
    vkCreateBuffer(dev, &ci, 0, &r.b);
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, r.b, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, findmem(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    vkAllocateMemory(dev, &ai, 0, &r.m); vkBindBufferMemory(dev, r.b, r.m, 0); vkMapMemory(dev, r.m, 0, size, 0, &r.p); memset(r.p, 0, size);
    return r;
}
typedef struct { VkImage i; VkImageView v; VkDeviceMemory m; } img_t;
static img_t mkimg(VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags u, VkImageAspectFlags asp) {
    img_t r;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, 0, 0, VK_IMAGE_TYPE_2D, f, {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, u, VK_SHARING_MODE_EXCLUSIVE, 0, 0, VK_IMAGE_LAYOUT_UNDEFINED};
    vkCreateImage(dev, &ci, 0, &r.i);
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, r.i, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, findmem(mr.memoryTypeBits, 0)};
    vkAllocateMemory(dev, &ai, 0, &r.m); vkBindImageMemory(dev, r.i, r.m, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, r.i, VK_IMAGE_VIEW_TYPE_2D, f, {0}, {asp, 0, 1, 0, 1}};
    vkCreateImageView(dev, &vi, 0, &r.v);
    return r;
}
static void barrier(VkCommandBuffer cb, VkImage i, VkImageAspectFlags asp, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, from, to, 0, 0, i, {asp, 0, 1, 0, 1}};
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, 0, 0, 0, 0, 0, 0, 1, &b};
    vkCmdPipelineBarrier2(cb, &d);
}

#define W 8
static VkDescriptorSetLayout dsl; static VkPipelineLayout pll; static VkDescriptorPool dp;
static buf_t bvp, bdr, bvb, bel, bfpc, bfpd, bread; static img_t color, tex2d, texd;
static VkSampler smp_lin, smp_cmp;
static VkCommandPool cp;

static float res[W * W][4];
static int render(const char *name, const char *vs, const char *fs, int ccw_front, int tex_unit, int shadow) {
    shaderc_compiler_t sc = shaderc_compiler_initialize(); shaderc_compile_options_t so = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(so, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
    shaderc_compilation_result_t r1 = shaderc_compile_into_spv(sc, vs, strlen(vs), shaderc_vertex_shader, "v", "main", so);
    shaderc_compilation_result_t r2 = shaderc_compile_into_spv(sc, fs, strlen(fs), shaderc_fragment_shader, "f", "main", so);
    if (shaderc_result_get_compilation_status(r1) || shaderc_result_get_compilation_status(r2)) { printf("%s: compile failed %s %s\n", name, shaderc_result_get_error_message(r1), shaderc_result_get_error_message(r2)); return 1; }
    VkShaderModuleCreateInfo m1 = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, shaderc_result_get_length(r1), (const uint32_t *)shaderc_result_get_bytes(r1)}, m2 = m1;
    m2.codeSize = shaderc_result_get_length(r2); m2.pCode = (const uint32_t *)shaderc_result_get_bytes(r2);
    VkShaderModule vm, fm; vkCreateShaderModule(dev, &m1, 0, &vm); vkCreateShaderModule(dev, &m2, 0, &fm);
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main"}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main"}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, 0, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport vp = {0, W, W, -W, 0, 1}; VkRect2D sc2 = {{0, 0}, {W, W}};   /* negative height: y flip, no shader flip */
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, 0, 0, 1, &vp, 1, &sc2};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, 0, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE,
        ccw_front ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE, 0, 0, 0, 0, 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, 0, 0, VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {0, 0, 0, 0, 0, 0, 0, 0xF};
    VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, 0, 0, 0, 0, 1, &cba};
    VkFormat cf = VK_FORMAT_R32G32B32A32_SFLOAT;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, 0, 0, 1, &cf};
    VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 2, st, &vin, &ia, 0, &vps, &rs, &ms, 0, &cbs, 0, pll};
    VkPipeline pipe; if (vkCreateGraphicsPipelines(dev, 0, 1, &gp, 0, &pipe)) { printf("%s: pipeline failed\n", name); return 1; }
    VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, dp, 1, &dsl}; VkDescriptorSet ds; vkAllocateDescriptorSets(dev, &dai, &ds);
    buf_t *bs[6] = {&bvp, &bdr, &bvb, NULL, &bfpc, &bfpd}; VkDescriptorBufferInfo bi[6]; VkWriteDescriptorSet wr[8]; int nw = 0;
    VkDescriptorType bt[6] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    for (int i = 0; i < 6; i++) if (bs[i]) { bi[i] = (VkDescriptorBufferInfo){bs[i]->b, 0, VK_WHOLE_SIZE}; wr[nw++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, ds, i, 0, 1, bt[i], 0, &bi[i]}; }
    VkDescriptorImageInfo ii = {shadow ? smp_cmp : smp_lin, shadow ? texd.v : tex2d.v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    if (tex_unit >= 0) wr[nw++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, ds, 16 + tex_unit, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(dev, nw, wr, 0, 0);
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1}; VkCommandBuffer cb; vkAllocateCommandBuffers(dev, &cai, &cb);
    VkCommandBufferBeginInfo bgi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(cb, &bgi);
    barrier(cb, color.i, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, 0, color.v, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, 0, 0, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, {.color = {{-7, -7, -7, -7}}}};
    VkRenderingInfo rinf = {VK_STRUCTURE_TYPE_RENDERING_INFO, 0, 0, {{0, 0}, {W, W}}, 1, 0, 1, &ca};
    vkCmdBeginRendering(cb, &rinf); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pll, 0, 1, &ds, 0, 0); vkCmdBindIndexBuffer(cb, bel.b, 0, VK_INDEX_TYPE_UINT32); vkCmdDrawIndexed(cb, 3, 1, 4, 0, 0);   /* (as rsx_vk.c: gl_VertexIndex = the element) */
    vkCmdEndRendering(cb);
    barrier(cb, color.i, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy bc = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {W, W, 1}};
    vkCmdCopyImageToBuffer(cb, color.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bread.b, 1, &bc);
    vkEndCommandBuffer(cb);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, 0, 0, 0, 0, 1, &cb}; vkQueueSubmit(q, 1, &si, 0); vkQueueWaitIdle(q);
    memcpy(res, bread.p, sizeof res);
    return 0;
}

static const uint32_t IDENT[4] = {0, 1, 2, 3};
static void set_src(fp_src_t *s, int type, int idx) { memset(s, 0, sizeof *s); s->type = type; s->index = idx; for (int k = 0; k < 4; k++) s->swz[k] = k; }
/* FP: one instruction  R0 = op(src0)  then END; ctl 0x40: c0 = R0 */
static int fp_prog(fp_insn_t *dec, uint8_t *dims, int op, int src_type, int input, int tex, const char *what) {
    fp_insn_t I; memset(&I, 0, sizeof I); I.op = op; I.dst = 0; I.mask = 0xF; I.input = input; I.tex = tex; I.exec_lt = I.exec_eq = I.exec_gt = 1;
    for (int k = 0; k < 4; k++) I.cond_swz[k] = k;
    set_src(&I.src[0], src_type, 0); set_src(&I.src[1], 0, 0); set_src(&I.src[2], 0, 0); I.end = 1;
    uint8_t b[64]; int sz = fp_enc(&I, b);
    return fp_decode_buf(b, sz, dec, 4);
}
static int fails;
static void expect(const char *what, int ok) { printf("  %-60s %s\n", what, ok ? "ok" : "FAIL"); if (!ok) fails++; }
static int near(float a, float b) { return fabsf(a - b) < 1e-3f; }

int main(void) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "t", 1, "t", 1, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &app};
    if (vkCreateInstance(&ici, 0, &inst)) { puts("no instance"); return 2; }
    uint32_t n = 0; vkEnumeratePhysicalDevices(inst, &n, 0); VkPhysicalDevice pds[8]; if (n > 8) n = 8; vkEnumeratePhysicalDevices(inst, &n, pds);
    pd = 0; for (uint32_t i = 0; i < n; i++) { VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(pds[i], &pr); if (!pd || pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) pd = pds[i]; }
    uint32_t nq = 8; VkQueueFamilyProperties qp[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    for (qfam = 0; qfam < nq; qfam++) if (qp[qfam].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, qfam, 1, &prio};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES}; f13.dynamicRendering = 1; f13.synchronization2 = 1;
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, 0, 1, &qci};
    vkCreateDevice(pd, &dci, 0, &dev); vkGetDeviceQueue(dev, qfam, 0, &q);

    VkDescriptorSetLayoutBinding lb[8]; int nb = 0; VkDescriptorType bt[6] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    for (int i = 0; i < 6; i++) if (i != 3) lb[nb++] = (VkDescriptorSetLayoutBinding){i, bt[i], 1, i < 4 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT, 0};
    lb[nb++] = (VkDescriptorSetLayoutBinding){16, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, 0};
    lb[nb++] = (VkDescriptorSetLayoutBinding){17, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, 0};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, nb, lb}; vkCreateDescriptorSetLayout(dev, &dl, 0, &dsl);
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &dsl}; vkCreatePipelineLayout(dev, &pl, 0, &pll);
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 400}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 400}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 100}};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 100, 3, ps}; vkCreateDescriptorPool(dev, &dpi, 0, &dp);
    VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, qfam}; vkCreateCommandPool(dev, &cpci, 0, &cp);
    bvp = mk(468 * 16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT); bdr = mk(sizeof(rsx_gpu_draw_cb_t), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT); bvb = mk(4096, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    bel = mk(256, VK_BUFFER_USAGE_INDEX_BUFFER_BIT); bfpc = mk(16 * 16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT); bfpd = mk(sizeof(rsx_gpu_fpd_cb_t), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    bread = mk(W * W * 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    color = mkimg(VK_FORMAT_R32G32B32A32_SFLOAT, W, W, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, 0, 0, VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0, 1, 0, 0, 0, 0, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK};
    vkCreateSampler(dev, &sci, 0, &smp_lin);
    sci.compareEnable = 1; sci.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL; vkCreateSampler(dev, &sci, 0, &smp_cmp);
    /* textures: RGBA8 2x2 (A,R,G,B stored raw: texel (x,y) = bytes {10+x, 20+y, 30, 40}) and D32 2x2 depths */
    tex2d = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 2, 2, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    texd = mkimg(VK_FORMAT_D32_SFLOAT, 2, 2, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    { buf_t st = mk(64, VK_BUFFER_USAGE_TRANSFER_SRC_BIT); uint8_t *p = st.p; for (int y = 0; y < 2; y++) for (int x = 0; x < 2; x++) { uint8_t *t = p + 4 * (y * 2 + x); t[0] = 10 + x * 100; t[1] = 20 + y * 100; t[2] = 30; t[3] = 40; }
      float *d = (float *)(p + 16); d[0] = 0.25f; d[1] = 0.75f; d[2] = 0.25f; d[3] = 0.75f;   /* depth texel (x,y) = 0.25 / 0.75 by x */
      VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1}; VkCommandBuffer cb; vkAllocateCommandBuffers(dev, &cai, &cb);
      VkCommandBufferBeginInfo bgi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(cb, &bgi);
      barrier(cb, tex2d.i, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); barrier(cb, texd.i, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      VkBufferImageCopy c1 = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {2, 2, 1}}, c2 = {16, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, {0, 0, 0}, {2, 2, 1}};
      vkCmdCopyBufferToImage(cb, st.b, tex2d.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c1); vkCmdCopyBufferToImage(cb, st.b, texd.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c2);
      barrier(cb, tex2d.i, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); barrier(cb, texd.i, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      vkEndCommandBuffer(cb); VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, 0, 0, 0, 0, 1, &cb}; vkQueueSubmit(q, 1, &si, 0); vkQueueWaitIdle(q); }

    /* VS: o[0] = v0 (position, window pixels), o[1] = v1 (colour) */
    vp_insn_t pi[2]; memset(pi, 0, sizeof pi);
    for (int i = 0; i < 2; i++) { pi[i].vec_op = 1; pi[i].input_index = i; for (int k = 0; k < 4; k++) pi[i].src[0].swz[k] = k; pi[i].src[0].type = 2; pi[i].vec_mask = 0xF; pi[i].vec_result = 1; pi[i].out_reg = i ? 1 : 0; pi[i].vec_tmp = 0x3F; pi[i].sca_tmp = 0x3F; pi[i].cond = 7; }
    pi[1].end = 1;
    memset(vpw, 0, sizeof vpw); for (int i = 0; i < 2; i++) vp_enc(&pi[i], vpw[i]);
    static char vs[1 << 20], fs[1 << 20]; uint32_t used;
    if (rsx_glsl_vp((const uint32_t (*)[4])vpw, 0, vs, sizeof vs, &used)) { puts("vp emit failed"); return 2; }
    /* vertex data: big-endian floats; triangle covers the top-left half of the target in window (y down) pixels */
    float pos[3][4] = {{0, 0, 0.5f, 1}, {W, 0, 0.5f, 1}, {0, W, 0.5f, 1}}, col[3][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}};
    uint8_t *vb = bvb.p; for (int v = 0; v < 3; v++) for (int k = 0; k < 4; k++) { uint32_t u; memcpy(&u, &pos[v][k], 4); u = __builtin_bswap32(u); memcpy(vb + 16 * v + 4 * k, &u, 4); memcpy(&u, &col[v][k], 4); u = __builtin_bswap32(u); memcpy(vb + 48 + 16 * v + 4 * k, &u, 4); }
    uint32_t *el = bel.p; el[0] = el[1] = el[2] = el[3] = 9; el[4] = 0; el[5] = 1; el[6] = 2;
    rsx_gpu_draw_cb_t dc; memset(&dc, 0, sizeof dc);
    for (int a = 0; a < 2; a++) { dc.afmt[a][0] = 2; dc.afmt[a][1] = 4; dc.afmt[a][2] = 16; dc.afmt[a][3] = 1; dc.abase[a][0] = a * 48; }
    dc.vscale[0] = dc.vscale[1] = dc.vscale[2] = 1; dc.surf[0] = dc.surf[1] = W; dc.vb_words = 1024;
    memcpy(bdr.p, &dc, sizeof dc);
    rsx_gpu_fpd_cb_t fd; memset(&fd, 0, sizeof fd);
    for (int u = 0; u < 16; u++) { fd.remap[u][0] = 0xE4; fd.remap[u][1] = 0xAA; fd.tex_size[u][0] = fd.tex_size[u][1] = 1; fd.tex_size[u][2] = fd.tex_size[u][3] = 1; }   /* identity selectors, ops: 2 (= take) per channel */
    fd.wps[0] = fd.wps[1] = 1;
    memcpy(bfpd.p, &fd, sizeof fd);

    fp_insn_t dec[4]; uint8_t dims[16]; memset(dims, 2, 16); int nf, nc;
    printf("VS+FS on lavapipe, target %dx%d, triangle (0,0)(8,0)(0,8) in y-down window pixels\n", W, W);
    /* WPOS */
    nf = fp_prog(dec, dims, 0x01, 1, 0, 0, "wpos"); rsx_glsl_fp(dec, nf, 0x40, dims, fs, sizeof fs, &nc);
    if (render("wpos", vs, fs, 1, -1, 0)) return 2;
    expect("top-left pixel (0,0) covered, WPOS = (0.5, 0.5)", near(res[0][0], 0.5f) && near(res[0][1], 0.5f));
    expect("pixel (x=2,y=1): WPOS = (2.5, 1.5) (row 0 = top)", near(res[1 * W + 2][0], 2.5f) && near(res[1 * W + 2][1], 1.5f));
    expect("(0,6) covered (row 6 from the top), WPOS y = 6.5", near(res[6 * W + 0][0], 0.5f) && near(res[6 * W + 0][1], 6.5f));
    expect("top-right (7,0) covered? (edge: x+y < 8 -> (6,0) in)", near(res[0 * W + 6][0], 6.5f));
    expect("bottom-right (7,7) not covered (clear value)", near(res[7 * W + 7][0], -7.0f));
    expect("WPOS.z = 0.5 depth, WPOS.w = 1/clip w = 1", near(res[0][2], 0.5f) && near(res[0][3], 1.0f));
    /* ddx / ddy of WPOS */
    nf = fp_prog(dec, dims, 0x15, 1, 0, 0, "ddx"); rsx_glsl_fp(dec, nf, 0x40, dims, fs, sizeof fs, &nc); render("ddx", vs, fs, 1, -1, 0);
    expect("ddx(WPOS) = (1,0,0,0)", near(res[1 * W + 1][0], 1) && near(res[1 * W + 1][1], 0));
    nf = fp_prog(dec, dims, 0x16, 1, 0, 0, "ddy"); rsx_glsl_fp(dec, nf, 0x40, dims, fs, sizeof fs, &nc); render("ddy", vs, fs, 1, -1, 0);
    expect("ddy(WPOS) = (0,+1,0,0): screen y grows downward like D3D", near(res[1 * W + 1][0], 0) && near(res[1 * W + 1][1], 1));
    /* front facing: the triangle (0,0)(8,0)(0,8) is clockwise on screen (y down) */
    nf = fp_prog(dec, dims, 0x01, 1, 14, 0, "ssa"); rsx_glsl_fp(dec, nf, 0x40, dims, fs, sizeof fs, &nc);
    render("ssa ccw", vs, fs, 1, -1, 0); expect("clockwise-on-screen triangle, front = CCW: back (-1)", near(res[0][0], -1));
    render("ssa cw", vs, fs, 0, -1, 0); expect("same with front = CW: front (+1)", near(res[0][0], 1));
    /* varying COL0 */
    nf = fp_prog(dec, dims, 0x01, 1, 1, 0, "col0"); rsx_glsl_fp(dec, nf, 0x40, dims, fs, sizeof fs, &nc); render("col0", vs, fs, 1, -1, 0);
    expect("COL0 interpolated: at pixel (0,0) mostly red, (0,6) mostly blue", res[0][0] > 0.8f && res[6 * W][2] > 0.7f && res[0][3] > 0.99f);
    expect("COL0 at (6,0) mostly green", res[6][1] > 0.8f);

    /* textures: TEX unit 0 (binding 16), coordinates from COL0 (t0): use a constant coordinate via src type 2 (fc[0]) */
    float *fc = bfpc.p;
    {   /* texel (1,0) = A 110, R 20, G 30, B 40 -> remap identity gives (R,G,B,A) = raw .yzwx of sampled RGBA8 */
        fc[0] = 0.75f; fc[1] = 0.25f; fc[2] = 0.5f; fc[3] = 1;
        fp_insn_t I; memset(&I, 0, sizeof I); I.op = 0x17; I.dst = 0; I.mask = 0xF; I.tex = 0; I.exec_lt = I.exec_eq = I.exec_gt = 1; for (int k = 0; k < 4; k++) I.cond_swz[k] = k;
        set_src(&I.src[0], 2, 0); set_src(&I.src[1], 0, 0); set_src(&I.src[2], 0, 0); I.has_const = 1; memcpy(I.constant, fc, 16); I.end = 1;
        uint8_t b[64]; int sz = fp_enc(&I, b); nf = fp_decode_buf(b, sz, dec, 4);
        rsx_glsl_fp(dec, nf, 0x40, dims, fs, sizeof fs, &nc);
        render("tex", vs, fs, 1, 0, 0);
        printf("  tex sample at (0.75,0.25) texel(1,0) rgba8 bytes (110,20,30,40) -> c0 = %g %g %g %g (remap 0xE4/0xAA)\n", res[0][0], res[0][1], res[0][2], res[0][3]);
        /* remap.x = selectors 0xE4 -> channel c takes raw[c]; raw is the sampled rgba (A,R,G,B stored): result = (raw.y, raw.z, raw.w, raw.x) */
        expect("tex remap: out = (raw.g, raw.b, raw.a, raw.r)", near(res[0][0], 20 / 255.f) && near(res[0][1], 30 / 255.f) && near(res[0][2], 40 / 255.f) && near(res[0][3], 110 / 255.f));
        /* shadow: depth texels 0.25 (x=0) / 0.75 (x=1); LESS_OR_EQUAL: ref <= texel -> 1 */
        uint8_t sd[16]; memset(sd, 2, 16); sd[0] = 0x82; fc[0] = 0.75f; fc[1] = 0.25f; fc[2] = 0.5f;   /* ref 0.5 vs texel x=1 (0.75): pass */
        memcpy(I.constant, fc, 16); sz = fp_enc(&I, b); nf = fp_decode_buf(b, sz, dec, 4); rsx_glsl_fp(dec, nf, 0x40, sd, fs, sizeof fs, &nc);
        render("shadow", vs, fs, 1, 0, 1);
        expect("shadow ref 0.5 vs depth 0.75: pass, all four channels 1", near(res[0][0], 1) && near(res[0][1], 1) && near(res[0][2], 1) && near(res[0][3], 1));
        fc[0] = 0.25f; fc[2] = 0.9f; memcpy(I.constant, fc, 16); sz = fp_enc(&I, b); nf = fp_decode_buf(b, sz, dec, 4); rsx_glsl_fp(dec, nf, 0x40, sd, fs, sizeof fs, &nc);
        render("shadow2", vs, fs, 1, 0, 1);
        expect("shadow ref 0.9 vs depth 0.25: fail, 0", near(res[0][0], 0) && near(res[0][3], 0));
    }
    printf("%s (%d failed)\n", fails ? "FAILED" : "all ok", fails);
    return fails != 0;
}
