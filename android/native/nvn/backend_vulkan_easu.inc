// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
//
// 可选的上屏 EASU 放大（AMD FidelityFX FSR1，MIT；原文与被移植的函数见 nvn_vk_easu_license.txt）。
// 默认关：开关是 debug.s2a.nvk_upscale（nvn_plat_flag("nvk_upscale",0)），发布包恒取缺省 0。
// 这里只提供「把源图合成到一张颜色附件」的一段录制；交换链创建参数一个字都不动
// （ci.imageUsage 本来就带 COLOR_ATTACHMENT_BIT）。由 backend_vulkan_wsi.inc 的 present 决定开/关。
#include "nvn_vk_easu_spv.h"
#include "nvn_vk_wsi_rotate_spv.h"
#include "nvn_vk_wsi_single_pass_spv.h"

// 打包校验用的标记：libs2arm_android.so 里带上这串字符串就要求 APK 带 assets/licenses/easu-fsr1-LICENSE.txt；
// 不带就不求（见 android/verify-apk.py 的 LICENSE_MARKERS）。
__attribute__((used, retain)) static const char k_easu_license_marker[] = "S2ARM_EASU_ffx_fsr1_mit";

typedef struct {
    float con[4][4];
    float dstOrigin[2];
    float dstSize[2];
    uint32_t swap_rb;
    uint32_t encode_srgb;   // 1 = 目标是无编码语义的 UNORM 交换链图，按 sRGB 写编码字节
    float uprightSize[2];   // 旋转前逻辑窗口尺寸（与 wsi_single_pass.frag 同约定）
    uint32_t transform;     // VkSurfaceTransformFlagBitsKHR: 1=ID, 2=ROT90, 4=ROT180, 8=ROT270
    uint32_t _pad;
} easu_push;
_Static_assert(sizeof(easu_push) == 104, "push constant layout must match easu.frag");

// 8 位四通道（UNORM / SRGB）算同一个族：EASU 逐通道独立，字节序只影响写出时的分量次序。
static int easu_is_8bit_rgba(VkFormat f) {
    return f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_B8G8R8A8_UNORM ||
           f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB;
}
static int easu_is_srgb(VkFormat f) {
    return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB;
}
static int easu_is_bgr(VkFormat f) {
    return f == VK_FORMAT_B8G8R8A8_UNORM || f == VK_FORMAT_B8G8R8A8_SRGB;
}

#define EASU_FB_N 8
enum present_pipe { PRESENT_EASU, PRESENT_ROTATE, PRESENT_SINGLE_PASS, PRESENT_PIPE_COUNT };

// 上屏放大快速路径优化开关：1 = 满屏跳清屏 + LOAD_OP_DONT_CARE + 精确 SHADER_READ_ONLY 屏障（保 UBWC）；0 = 回退旧路径。
static int easu_opt_on(void) {
    return nvn_plat_flag("nvk_easu_opt", 1) != 0;
}

// 上屏放大算法开关：1 = 5-tap Catmull-Rom + 邻域抗振铃 + 内联 CAS 锐化（默认）；0 = 回退 12-tap EASU。
static int easu_mode(void) {
    return nvn_plat_flag("nvk_easu_mode", 1) != 0;
}

static struct {
    VkShaderModule vs, fs[PRESENT_PIPE_COUNT];
    VkShaderModule fs_easu_fast;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkSampler sampler, linear_sampler;
    VkRenderPass pass;
    VkRenderPass pass_dontcare;
    VkPipeline pipe[PRESENT_PIPE_COUNT];
    VkPipeline pipe_easu_fast[40];  // (tr_slot*8)|(full_cover<<2)|(encode_srgb<<1)|swap_rb
    VkFormat fmt;
    int failed[PRESENT_PIPE_COUNT];
    int fast_failed;
    // 交换链图是按 句柄+代 复用的：换代（重建交换链）时整表作废。
    struct { VkImage img; VkImageView view; VkFramebuffer fb; VkExtent2D ext; uint32_t level; } fb[EASU_FB_N];
    unsigned nfb, nextfb;
    uint32_t fgen;
} g_easu;
static pthread_mutex_t g_easu_mu = PTHREAD_MUTEX_INITIALIZER;

// 上屏 pass 的 GPU 时间（诊断）：一对时间戳包住这一 pass，隔一帧回读（不等待，不卡呈现线程）。
// 口径：只含这一 pass 的命令；不含取图等待、不含缓存刷新、不含呈现。
#define EASU_QSLOTS 8u
static struct {
    VkQueryPool pool;
    double period_ns;      // 每个时间戳计数换算成纳秒
    int inited;
    uint32_t slot;
    uint64_t sum_ns, n;
} g_easu_q;

static void easu_q_init_locked(void) {
    if (g_easu_q.inited) return;
    g_easu_q.inited = 1;
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(g.phys, &pp);
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nq, NULL);
    if (!nq) return;
    VkQueueFamilyProperties *qf = calloc(nq, sizeof *qf);
    if (!qf) return;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nq, qf);
    uint32_t bits = 0;
    for (uint32_t i = 0; i < nq; i++) if (qf[i].timestampValidBits > bits) bits = qf[i].timestampValidBits;
    free(qf);
    if (!bits || pp.limits.timestampPeriod <= 0.0f) return;   // 这个设备不记，上屏照旧
    VkQueryPoolCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    ci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    ci.queryCount = EASU_QSLOTS * 2u;
    if (vkCreateQueryPool(g.d, &ci, NULL, &g_easu_q.pool) != VK_SUCCESS) { g_easu_q.pool = VK_NULL_HANDLE; return; }
    g_easu_q.period_ns = (double)pp.limits.timestampPeriod;
}

static uint64_t g_easu_hits;   // 诊断：真正走了 EASU 通道的上屏次数（测试与真机读数用）
uint64_t s2a_vk_easu_hits(void) { return __atomic_load_n(&g_easu_hits, __ATOMIC_RELAXED); }

static void easu_fb_clear_locked(void) {
    for (unsigned i = 0; i < g_easu.nfb; i++) {
        if (g_easu.fb[i].fb) vkDestroyFramebuffer(g.d, g_easu.fb[i].fb, NULL);
        if (g_easu.fb[i].view) vkDestroyImageView(g.d, g_easu.fb[i].view, NULL);
    }
    memset(g_easu.fb, 0, sizeof g_easu.fb);
    g_easu.nfb = g_easu.nextfb = 0;
}

static void tensor_close_locked(void);
static void dlss_close_locked(void);
static void easu_close(void) {
    pthread_mutex_lock(&g_easu_mu);
    easu_fb_clear_locked();
    if (g_easu_q.pool) vkDestroyQueryPool(g.d, g_easu_q.pool, NULL);
    memset(&g_easu_q, 0, sizeof g_easu_q);
    for (unsigned i = 0; i < PRESENT_PIPE_COUNT; i++) if (g_easu.pipe[i]) vkDestroyPipeline(g.d, g_easu.pipe[i], NULL);
    for (unsigned i = 0; i < 40; i++) if (g_easu.pipe_easu_fast[i]) vkDestroyPipeline(g.d, g_easu.pipe_easu_fast[i], NULL);
    if (g_easu.pass_dontcare) vkDestroyRenderPass(g.d, g_easu.pass_dontcare, NULL);
    if (g_easu.pass) vkDestroyRenderPass(g.d, g_easu.pass, NULL);
    if (g_easu.fs_easu_fast) vkDestroyShaderModule(g.d, g_easu.fs_easu_fast, NULL);
    for (unsigned i = 0; i < PRESENT_PIPE_COUNT; i++) if (g_easu.fs[i]) vkDestroyShaderModule(g.d, g_easu.fs[i], NULL);
    if (g_easu.vs) vkDestroyShaderModule(g.d, g_easu.vs, NULL);
    if (g_easu.layout) vkDestroyPipelineLayout(g.d, g_easu.layout, NULL);
    if (g_easu.dsl) vkDestroyDescriptorSetLayout(g.d, g_easu.dsl, NULL);
    if (g_easu.linear_sampler) vkDestroySampler(g.d, g_easu.linear_sampler, NULL);
    if (g_easu.sampler) vkDestroySampler(g.d, g_easu.sampler, NULL);
    memset(&g_easu, 0, sizeof g_easu);
    tensor_close_locked();   // 张量核顶替的两个计算核（本文件末尾）
    dlss_close_locked();     // DLSS 时域超分核
    pthread_mutex_unlock(&g_easu_mu);
}

static int easu_module(const uint32_t *words, size_t bytes, VkShaderModule *out) {
    VkShaderModuleCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO; ci.codeSize = bytes; ci.pCode = words;
    return vkCreateShaderModule(g.d, &ci, NULL, out) == VK_SUCCESS;
}

// 调用者持 g_easu_mu。EASU 的 gather 和旋转共用最近邻采样器。
static VkSampler present_sampler_locked(VkFilter filter) {
    VkSampler *sampler = filter == VK_FILTER_LINEAR ? &g_easu.linear_sampler : &g_easu.sampler;
    if (!*sampler) {
        VkSamplerCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = filter, .minFilter = filter, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        if (vkCreateSampler(g.d, &ci, NULL, sampler) != VK_SUCCESS) return VK_NULL_HANDLE;
    }
    return *sampler;
}

// 调用者持 g_easu_mu。渲染通道只带一个颜色附件、开时清黑。
// 单遍呈现用全图 renderArea 清背景，用 scissor 限定画面。
// 首末布局都用 COLOR_ATTACHMENT_OPTIMAL：present 自己负责 UNDEFINED→附件、附件→PRESENT。
static int easu_pipelines_locked(VkFormat fmt, enum present_pipe mode) {
    if (g_easu.failed[mode]) return 0;
    if (mode == PRESENT_EASU) easu_q_init_locked();
    if (g_easu.fmt == fmt && g_easu.pipe[mode]) return 1;
    if (g_easu.fmt != fmt) {
        for (unsigned i = 0; i < PRESENT_PIPE_COUNT; i++) if (g_easu.pipe[i]) {
            vkDestroyPipeline(g.d, g_easu.pipe[i], NULL); g_easu.pipe[i] = VK_NULL_HANDLE;
        }
        for (unsigned i = 0; i < 40; i++) if (g_easu.pipe_easu_fast[i]) {
            vkDestroyPipeline(g.d, g_easu.pipe_easu_fast[i], NULL); g_easu.pipe_easu_fast[i] = VK_NULL_HANDLE;
        }
        easu_fb_clear_locked();   // 帧缓冲绑在旧通道上
        if (g_easu.pass_dontcare) { vkDestroyRenderPass(g.d, g_easu.pass_dontcare, NULL); g_easu.pass_dontcare = VK_NULL_HANDLE; }
        if (g_easu.pass) { vkDestroyRenderPass(g.d, g_easu.pass, NULL); g_easu.pass = VK_NULL_HANDLE; }
        g_easu.fast_failed = 0;
    }
    if (!g_easu.vs && !easu_module(k_easu_vs, sizeof k_easu_vs, &g_easu.vs)) { g_easu.failed[mode] = 1; return 0; }
    static const struct { const uint32_t *words; size_t bytes; } shaders[PRESENT_PIPE_COUNT] = {
        [PRESENT_EASU] = {k_easu_fs, sizeof k_easu_fs},
        [PRESENT_ROTATE] = {k_wsi_rotate_fs, sizeof k_wsi_rotate_fs},
        [PRESENT_SINGLE_PASS] = {k_wsi_single_pass_fs, sizeof k_wsi_single_pass_fs},
    };
    if (!g_easu.fs[mode] && !easu_module(shaders[mode].words, shaders[mode].bytes, &g_easu.fs[mode])) { g_easu.failed[mode] = 1; return 0; }
    if (!g_easu.dsl) {
        VkDescriptorSetLayoutBinding b; memset(&b, 0, sizeof b);
        b.binding = 0; b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; b.descriptorCount = 1;
        b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo ci; memset(&ci, 0, sizeof ci);
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO; ci.bindingCount = 1; ci.pBindings = &b;
        if (vkCreateDescriptorSetLayout(g.d, &ci, NULL, &g_easu.dsl) != VK_SUCCESS) { g_easu.failed[mode] = 1; return 0; }
    }
    if (!g_easu.layout) {
        VkPushConstantRange push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(easu_push)};
        VkPipelineLayoutCreateInfo ci; memset(&ci, 0, sizeof ci);
        ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO; ci.setLayoutCount = 1; ci.pSetLayouts = &g_easu.dsl;
        ci.pushConstantRangeCount = 1; ci.pPushConstantRanges = &push;
        if (vkCreatePipelineLayout(g.d, &ci, NULL, &g_easu.layout) != VK_SUCCESS) { g_easu.failed[mode] = 1; return 0; }
    }
    if (!present_sampler_locked(VK_FILTER_NEAREST)) { g_easu.failed[mode] = 1; return 0; }
    if (!g_easu.pass) {
        VkAttachmentDescription a; memset(&a, 0, sizeof a);
        a.format = fmt; a.samples = VK_SAMPLE_COUNT_1_BIT;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; a.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sp; memset(&sp, 0, sizeof sp);
        sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &ref;
        VkRenderPassCreateInfo ci; memset(&ci, 0, sizeof ci);
        ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO; ci.attachmentCount = 1; ci.pAttachments = &a;
        ci.subpassCount = 1; ci.pSubpasses = &sp;
        if (vkCreateRenderPass(g.d, &ci, NULL, &g_easu.pass) != VK_SUCCESS) { g_easu.failed[mode] = 1; return 0; }
    }
    if (!g_easu.pass_dontcare) {
        VkAttachmentDescription a; memset(&a, 0, sizeof a);
        a.format = fmt; a.samples = VK_SAMPLE_COUNT_1_BIT;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; a.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sp; memset(&sp, 0, sizeof sp);
        sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &ref;
        VkRenderPassCreateInfo ci; memset(&ci, 0, sizeof ci);
        ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO; ci.attachmentCount = 1; ci.pAttachments = &a;
        ci.subpassCount = 1; ci.pSubpasses = &sp;
        (void)vkCreateRenderPass(g.d, &ci, NULL, &g_easu.pass_dontcare);
    }
    VkPipelineShaderStageCreateInfo stages[2]; memset(stages, 0, sizeof stages);
    for (unsigned i = 0; i < 2; i++) { stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; stages[i].pName = "main"; }
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = g_easu.vs;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = g_easu.fs[mode];
    VkPipelineVertexInputStateCreateInfo vi; memset(&vi, 0, sizeof vi); vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo ia; memset(&ia, 0, sizeof ia); ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp; memset(&vp, 0, sizeof vp); vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs; memset(&rs, 0, sizeof rs); rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms; memset(&ms, 0, sizeof ms); ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba; memset(&ba, 0, sizeof ba); ba.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo cb; memset(&cb, 0, sizeof cb); cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1; cb.pAttachments = &ba;
    VkDynamicState dyns[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn; memset(&dyn, 0, sizeof dyn); dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2; dyn.pDynamicStates = dyns;
    VkGraphicsPipelineCreateInfo ci; memset(&ci, 0, sizeof ci); ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    ci.stageCount = 2; ci.pStages = stages; ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia; ci.pViewportState = &vp;
    ci.pRasterizationState = &rs; ci.pMultisampleState = &ms; ci.pColorBlendState = &cb; ci.pDynamicState = &dyn;
    ci.layout = g_easu.layout; ci.renderPass = g_easu.pass;
    if (vkCreateGraphicsPipelines(g.d, g_plc, 1, &ci, NULL, &g_easu.pipe[mode]) != VK_SUCCESS) { g_easu.failed[mode] = 1; return 0; }
    plc_created();
    g_easu.fmt = fmt;
    return 1;
}

// 调用者持 g_easu_mu。按 (swap_rb, encode_srgb, full_cover) 特化编译 5-tap Catmull-Rom + CAS 管线；失败返回 NULL 回退 12-tap EASU。
static unsigned easu_transform_slot(uint32_t tr) {
    if (tr == 1u) return 1u;
    if (tr == 2u) return 2u;
    if (tr == 4u) return 3u;
    if (tr == 8u) return 4u;
    return 0u;
}
static VkPipeline easu_fast_pipeline_locked(VkFormat fmt, uint32_t swap_rb, uint32_t encode_srgb, uint32_t full_cover, uint32_t transform) {
    if (g_easu.fast_failed || !easu_pipelines_locked(fmt, PRESENT_EASU)) return VK_NULL_HANDLE;
    const unsigned tslot = easu_transform_slot(transform);
    const uint32_t spec_tr = tslot ? transform : 0u;
    const unsigned idx = (tslot << 3) | ((full_cover ? 1u : 0u) << 2) | ((encode_srgb ? 1u : 0u) << 1) | (swap_rb ? 1u : 0u);
    if (g_easu.pipe_easu_fast[idx]) return g_easu.pipe_easu_fast[idx];
    if (!g_easu.fs_easu_fast && !easu_module(k_easu_fast_fs, sizeof k_easu_fast_fs, &g_easu.fs_easu_fast)) {
        g_easu.fast_failed = 1; return VK_NULL_HANDLE;
    }
    const uint32_t spec_vals[4] = { swap_rb ? 1u : 0u, encode_srgb ? 1u : 0u, full_cover ? 1u : 0u, spec_tr };
    const VkSpecializationMapEntry spec_map[4] = {
        { 0, 0 * sizeof(uint32_t), sizeof(uint32_t) },
        { 1, 1 * sizeof(uint32_t), sizeof(uint32_t) },
        { 2, 2 * sizeof(uint32_t), sizeof(uint32_t) },
        { 3, 3 * sizeof(uint32_t), sizeof(uint32_t) },
    };
    const VkSpecializationInfo spec = { 4, spec_map, sizeof spec_vals, spec_vals };
    VkPipelineShaderStageCreateInfo stages[2]; memset(stages, 0, sizeof stages);
    for (unsigned i = 0; i < 2; i++) { stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; stages[i].pName = "main"; }
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = g_easu.vs;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = g_easu.fs_easu_fast; stages[1].pSpecializationInfo = &spec;
    VkPipelineVertexInputStateCreateInfo vi; memset(&vi, 0, sizeof vi); vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo ia; memset(&ia, 0, sizeof ia); ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp; memset(&vp, 0, sizeof vp); vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs; memset(&rs, 0, sizeof rs); rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms; memset(&ms, 0, sizeof ms); ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba; memset(&ba, 0, sizeof ba); ba.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo cb; memset(&cb, 0, sizeof cb); cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1; cb.pAttachments = &ba;
    VkDynamicState dyns[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn; memset(&dyn, 0, sizeof dyn); dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2; dyn.pDynamicStates = dyns;
    VkGraphicsPipelineCreateInfo ci; memset(&ci, 0, sizeof ci); ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    ci.stageCount = 2; ci.pStages = stages; ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia; ci.pViewportState = &vp;
    ci.pRasterizationState = &rs; ci.pMultisampleState = &ms; ci.pColorBlendState = &cb; ci.pDynamicState = &dyn;
    ci.layout = g_easu.layout; ci.renderPass = g_easu.pass;
    if (vkCreateGraphicsPipelines(g.d, g_plc, 1, &ci, NULL, &g_easu.pipe_easu_fast[idx]) != VK_SUCCESS) {
        g_easu.fast_failed = 1; return VK_NULL_HANDLE;
    }
    plc_created();
    return g_easu.pipe_easu_fast[idx];
}

// 调用者持 g_easu_mu。交换链图句柄+代相同就复用帧缓冲；换代时整表重建。
static VkFramebuffer easu_framebuffer_locked(VkImage img, VkExtent2D ext, uint32_t level, uint32_t gen) {
    if (gen != g_easu.fgen) { easu_fb_clear_locked(); g_easu.fgen = gen; }
    for (unsigned i = 0; i < g_easu.nfb; i++)
        if (g_easu.fb[i].img == img && g_easu.fb[i].level == level &&
            g_easu.fb[i].ext.width == ext.width && g_easu.fb[i].ext.height == ext.height) return g_easu.fb[i].fb;
    unsigned slot;
    if (g_easu.nfb < EASU_FB_N) slot = g_easu.nfb++;
    else { slot = g_easu.nextfb; g_easu.nextfb = (g_easu.nextfb + 1) % EASU_FB_N;
           if (g_easu.fb[slot].fb) vkDestroyFramebuffer(g.d, g_easu.fb[slot].fb, NULL);
           if (g_easu.fb[slot].view) vkDestroyImageView(g.d, g_easu.fb[slot].view, NULL);
           memset(&g_easu.fb[slot], 0, sizeof g_easu.fb[slot]); }
    VkImageViewCreateInfo vi; memset(&vi, 0, sizeof vi); vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = g_easu.fmt;
    vi.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, 1};
    if (vkCreateImageView(g.d, &vi, NULL, &g_easu.fb[slot].view) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkImageView att = g_easu.fb[slot].view;
    VkFramebufferCreateInfo fi; memset(&fi, 0, sizeof fi); fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fi.renderPass = g_easu.pass; fi.attachmentCount = 1; fi.pAttachments = &att;
    fi.width = ext.width; fi.height = ext.height; fi.layers = 1;
    if (vkCreateFramebuffer(g.d, &fi, NULL, &g_easu.fb[slot].fb) != VK_SUCCESS) return VK_NULL_HANDLE;
    g_easu.fb[slot].img = img; g_easu.fb[slot].ext = ext; g_easu.fb[slot].level = level;
    return g_easu.fb[slot].fb;
}

// 能走 EASU 的前提：源与目标同格式（两侧都是 8 位 RGBA/BGRA，通道序不会在采样与写出之间交叉）、
// 单采样、源可采样。不满足就返回 0，调用方回落 blit 并打日志。
static int easu_eligible(struct nvn_gpu_tex_s *st, VkFormat dstfmt) {
    if (!st || st->samples != 1) return 0;
    if (!easu_is_8bit_rgba(st->format) || !easu_is_8bit_rgba(dstfmt)) return 0;
    // sRGB 源 + UNORM 目标：采样自动线性化，写出时按 encode 谓词编码（见 easu_compose 的 encode_srgb），允许。
    // 反向（UNORM 源 + sRGB 目标）不做：那会把原始字节当线性再编码，颜色错。
    if (!easu_is_srgb(st->format) && easu_is_srgb(dstfmt)) return 0;
    if (!(st->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    return 1;
}

// 与实际录制共用归一化矩形，WSI 可在任何临时 clear/barrier 前识别自然回退。
struct easu_rects {
    uint32_t lw, lh;
    int32_t sx, sy, sw, sh, dx, dy, dw, dh;
};
enum easu_rect_fit { EASU_RECT_INVALID, EASU_RECT_SKIP, EASU_RECT_ATTEMPT };
// 无效矩形仍按原失败路径诊断；同尺寸/双轴整数倍率自然跳过。
static int easu_rects_prepare(struct nvn_gpu_view_s *sv, VkExtent2D dstExtent,
                             const int32_t crop[4], const int32_t dstrect[4], struct easu_rects *out) {
    struct nvn_gpu_tex_s *st = sv->tex;
    uint32_t lw = st->w >> sv->base_level, lh = st->h >> sv->base_level;
    if (!lw) lw = 1;
    if (!lh) lh = 1;
    int32_t sx = crop[0], sy = crop[1], sw = crop[2], sh = crop[3];
    if (sw <= 0 || sh <= 0) { sx = 0; sy = 0; sw = (int32_t)lw; sh = (int32_t)lh; }
    int32_t dx = dstrect[0], dy = dstrect[1], dw = dstrect[2], dh = dstrect[3];
    if (dw <= 0 || dh <= 0) { dx = 0; dy = 0; dw = (int32_t)dstExtent.width; dh = (int32_t)dstExtent.height; }
    if (sx < 0 || sy < 0 || (uint32_t)(sx + sw) > lw || (uint32_t)(sy + sh) > lh ||
        dx < 0 || dy < 0 || (uint32_t)(dx + dw) > dstExtent.width || (uint32_t)(dy + dh) > dstExtent.height) return EASU_RECT_INVALID;
    *out = (struct easu_rects){lw, lh, sx, sy, sw, sh, dx, dy, dw, dh};
    // 整数倍或同尺寸没有上采样的余量，交给原来的 blit。
    if (sw == dw && sh == dh) return EASU_RECT_SKIP;
    if (dw % sw == 0 && dh % sh == 0) return EASU_RECT_SKIP;

    return EASU_RECT_ATTEMPT;
}

// 把 sv 按 crop→dst 放大画到 dstImg 的 dstrect 区域。返回 1 = 已录制；0 = 无法录制（调用方回落）。
static int easu_compose(struct nvn_gpu_cmd_s *c, VkImage dstImg, VkExtent2D dstExtent,
                        VkExtent2D logicalExtent, VkSurfaceTransformFlagBitsKHR transform,
                        VkRect2D physScissor, uint32_t dstLevel,
                        VkFormat dstfmt, struct nvn_gpu_view_s *sv, const struct easu_rects *rect,
                        int flip_y, uint32_t surface_gen, int encode_srgb) {
    struct nvn_gpu_tex_s *st = sv->tex;
    uint32_t lw = rect->lw, lh = rect->lh;
    int32_t sx = rect->sx, sy = rect->sy, sw = rect->sw, sh = rect->sh;
    int32_t dx = rect->dx, dy = rect->dy, dw = rect->dw, dh = rect->dh;

    const int opt = easu_opt_on();
    const int emode = easu_mode();
    const uint32_t swap_rb = (easu_is_bgr(st->format) != easu_is_bgr(dstfmt)) ? 1u : 0u;
    const uint32_t enc = encode_srgb ? 1u : 0u;
    const uint32_t full_cover = (dx == 0 && dy == 0 && (uint32_t)dw == logicalExtent.width && (uint32_t)dh == logicalExtent.height) ? 1u : 0u;

    pthread_mutex_lock(&g_easu_mu);
    int ready = easu_pipelines_locked(dstfmt, PRESENT_EASU);   // 通道与管线按目标格式建（源可以是另一种字节序）
    VkPipeline fast_pipe = (ready && emode) ? easu_fast_pipeline_locked(dstfmt, swap_rb, enc, full_cover, (uint32_t)transform) : VK_NULL_HANDLE;
    VkPipeline use_pipe = fast_pipe ? fast_pipe : g_easu.pipe[PRESENT_EASU];
    const int using_fast = fast_pipe != VK_NULL_HANDLE;
    VkSampler use_sampler = ready ? present_sampler_locked(using_fast ? VK_FILTER_LINEAR : VK_FILTER_NEAREST) : VK_NULL_HANDLE;
    VkRenderPass use_pass = (opt && full_cover && g_easu.pass_dontcare) ? g_easu.pass_dontcare : g_easu.pass;
    VkFramebuffer fb = ready ? easu_framebuffer_locked(dstImg, dstExtent, dstLevel, surface_gen) : VK_NULL_HANDLE;
    VkQueryPool qp = g_easu_q.pool;
    pthread_mutex_unlock(&g_easu_mu);
    {
        static int last_mode = -1;
        const int mode_tag = ((int)transform << 4) | (opt ? 4 : 0) | (using_fast ? 2 : 0) | (use_pass == g_easu.pass_dontcare ? 1 : 0);
        if (ready && mode_tag != last_mode) {
            last_mode = mode_tag;
            g_easu_q.sum_ns = 0; g_easu_q.n = 0;
            char b[256];
            snprintf(b, sizeof b, "EASU 管线模式：mode=%d(%s) opt=%d dontcare=%d full_cover=%u swap_rb=%u encode_srgb=%u prerot=0x%x",
                     using_fast ? 1 : 0, using_fast ? "5tap-fp16-cas" : "12tap-fp32", opt,
                     use_pass == g_easu.pass_dontcare, full_cover, swap_rb, enc, (unsigned)transform);
            nvn_plat_log(NVN_PLAT_LOG_INFO, "gpu", b);
        }
    }
    // 隔一帧回读上一槽：池里两帧前的命令多半已完成，取不到就跳过，绝不等待。
    if (qp && g_easu_q.slot > 0) {
        uint32_t prev = (g_easu_q.slot + EASU_QSLOTS - 1u) % EASU_QSLOTS;
        uint64_t r[2] = {0, 0};
        if (vkGetQueryPoolResults(g.d, qp, prev * 2u, 2, sizeof r, r, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && r[1] > r[0]) {
            g_easu_q.sum_ns += (uint64_t)((double)(r[1] - r[0]) * g_easu_q.period_ns);
            if (++g_easu_q.n >= 300) {
                char b[260];
                snprintf(b, sizeof b, "EASU 上屏 pass GPU 时间（近 %llu 帧平均，mode=%d(%s) opt=%d）：%.3f 毫秒（只含该 pass，不含取图等待与缓存刷新）",
                         (unsigned long long)g_easu_q.n, using_fast ? 1 : 0, using_fast ? "5tap-fp16-cas" : "12tap-fp32", opt,
                         (double)g_easu_q.sum_ns / (double)g_easu_q.n / 1e6);
                nvn_plat_log(NVN_PLAT_LOG_INFO, "gpu", b);
                g_easu_q.sum_ns = 0; g_easu_q.n = 0;
            }
        }
    }
    if (!fb || !use_pipe || !use_sampler) return 0;

    VkDescriptorSet set;
    if (!alloc_sets(c, &g_easu.dsl, 1, &set, NULL, 0, 0)) return 0;   // 超分自己的描述符组不属于任何管线，不进回收（#1096）
    VkDescriptorImageInfo img; memset(&img, 0, sizeof img);
    img.sampler = use_sampler; img.imageView = sv->view;
    img.imageLayout = opt ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet wr; memset(&wr, 0, sizeof wr);
    wr.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; wr.dstSet = set; wr.dstBinding = 0;
    wr.descriptorCount = 1; wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr.pImageInfo = &img;
    vkUpdateDescriptorSets(g.d, 1, &wr, 0, NULL);
    cmd_ref(c, sv, REF_VIEW);

    easu_push p; memset(&p, 0, sizeof p);
    const float fw = (float)lw, fh = (float)lh;
    const float sx_scale = (float)sw / (float)dw, sy_scale = (float)sh / (float)dh;
    // 输出像素中心 -> 源存储坐标（y 向下），裁剪偏移与垂直翻转都折进这一条仿射。
    p.con[0][0] = sx_scale;
    p.con[0][2] = (float)sx + 0.5f * sx_scale - 0.5f;
    p.con[0][1] = flip_y ? -sy_scale : sy_scale;
    // 翻转在裁剪矩形内做：目标第 0 行取裁剪的末行（sy + sh − 1）。旧式按整图高度 lh−1−sy 锚定，
    //   裁剪没顶到图顶时（掌机 1280x720 裁进 1920x1080 的窗口图）取样带会整条下移 lh−sh−sy 行，
    //   上屏上下各半屏（2026-12-11 真机）；裁剪等于整图时两式相同，主机档不受影响
    p.con[0][3] = flip_y ? ((float)(sy + sh) - (0.5f * sy_scale + 0.5f))
                         : ((float)sy + 0.5f * sy_scale - 0.5f);
    p.con[1][0] = 1.0f / fw; p.con[1][1] = 1.0f / fh;
    p.con[1][2] = 1.0f / fw; p.con[1][3] = -1.0f / fh;
    p.con[2][0] = -1.0f / fw; p.con[2][1] = 2.0f / fh;
    p.con[2][2] = 1.0f / fw;  p.con[2][3] = 2.0f / fh;
    p.con[3][0] = 0.0f; p.con[3][1] = 4.0f / fh; p.con[3][2] = 0.0f; p.con[3][3] = 0.0f;
    p.dstOrigin[0] = (float)dx; p.dstOrigin[1] = (float)dy;
    p.dstSize[0] = (float)dw; p.dstSize[1] = (float)dh;
    p.swap_rb = swap_rb;
    // 与 backend_vulkan_wsi.inc 的 encode 谓词同一口径：sRGB 源 + 非线性 UNORM 交换链要写编码后的字节。
    p.encode_srgb = enc;
    p.uprightSize[0] = (float)logicalExtent.width;
    p.uprightSize[1] = (float)logicalExtent.height;
    p.transform = (uint32_t)transform;

    if (opt) {
        // 精确源图屏障：过渡至 SHADER_READ_ONLY_OPTIMAL（解锁只读硬件压缩采样，避免 ALL_COMMANDS 全管线停顿）
        image_barrier(c, st, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    } else {
        full_barrier(c);
        image_barrier(c, st, VK_IMAGE_LAYOUT_GENERAL);
    }
    VkViewport vp = {(float)physScissor.offset.x, (float)physScissor.offset.y,
                     (float)physScissor.extent.width, (float)physScissor.extent.height, 0.0f, 1.0f};
    VkRect2D sc = physScissor;
    VkClearValue clear; memset(&clear, 0, sizeof clear); clear.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo rp; memset(&rp, 0, sizeof rp); rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass = use_pass; rp.framebuffer = fb;
    rp.renderArea = sc;
    rp.clearValueCount = (use_pass == g_easu.pass_dontcare) ? 0u : 1u;
    rp.pClearValues = (use_pass == g_easu.pass_dontcare) ? NULL : &clear;
    uint32_t qs = g_easu_q.slot % EASU_QSLOTS;
    if (qp) {
        vkCmdResetQueryPool(c->cb, qp, qs * 2u, 2);
        vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, qs * 2u);
    }
    vkCmdBeginRenderPass(c->cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, use_pipe);
    vkCmdSetViewport(c->cb, 0, 1, &vp);
    vkCmdSetScissor(c->cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_easu.layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(c->cb, g_easu.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
    vkCmdDraw(c->cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(c->cb);
    if (qp) {
        vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, qs * 2u + 1u);
        g_easu_q.slot++;
    }
    // 抽象绑定/动态状态仍属于调用方；物理命令缓冲被辅助绘制改过，下一笔须全部重发。
    es_reset(c); memset(c->dsh_ok, 0, sizeof c->dsh_ok); cmd_desc_invalidate(c, 3); c->desc_point = 0;
    __atomic_add_fetch(&g_easu_hits, 1, __ATOMIC_RELAXED);
    return 1;
}

// ---------- 张量核超分网络顶替（回放 rp_tensor.inc；nvn_backend.h nvn_gpu_tensor_domain / nvn_gpu_easu）----------
// 两个计算核（nvn_vk_tensor_spv.h，blit_shaders/tensor_dom.comp、easu.comp）：同一张描述符组布局（0 = 源的组合采样、1 = RGBA16F 存储图像）、各自的推常量。
//   管线首用时建（两个小核，驱动编毫秒级），挂在 g_easu_mu 下，随 easu_close 放。写的一律是回放自持的 RGBA16F 临时图：
//   落到游戏贴图那一步由回放走 nvn_gpu_blit（换格式、布局与读写跟踪照旧），这里不碰游戏贴图的写记账
#include "nvn_vk_tensor_spv.h"
enum { TENSOR_K_DOM, TENSOR_K_EASU, TENSOR_K_N };
static struct {
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout[TENSOR_K_N];
    VkShaderModule mod[TENSOR_K_N];
    VkPipeline pipe[TENSOR_K_N];
    int failed;
} g_tensor;
static uint64_t g_tensor_runs[TENSOR_K_N];   // 诊断 / 单测：两个核各录了几次
uint64_t s2a_vk_tensor_runs(int k) { return k >= 0 && k < TENSOR_K_N ? __atomic_load_n(&g_tensor_runs[k], __ATOMIC_RELAXED) : 0; }

typedef struct { int32_t origin[2]; uint32_t size[2]; uint32_t dom; } tensor_dom_push;
typedef struct { float con[4][4]; uint32_t dst_size[2]; } tensor_easu_push;
_Static_assert(sizeof(tensor_dom_push) == 20, "push constant layout must match tensor_dom.comp");
_Static_assert(sizeof(tensor_easu_push) == 72, "push constant layout must match easu.comp");

static void tensor_close_locked(void) {
    for (int k = 0; k < TENSOR_K_N; k++) {
        if (g_tensor.pipe[k]) vkDestroyPipeline(g.d, g_tensor.pipe[k], NULL);
        if (g_tensor.layout[k]) vkDestroyPipelineLayout(g.d, g_tensor.layout[k], NULL);
        if (g_tensor.mod[k]) vkDestroyShaderModule(g.d, g_tensor.mod[k], NULL);
    }
    if (g_tensor.dsl) vkDestroyDescriptorSetLayout(g.d, g_tensor.dsl, NULL);
    memset(&g_tensor, 0, sizeof g_tensor);
}

// 调用者持 g_easu_mu
static int tensor_pipe_locked(int k) {
    if (g_tensor.failed) return 0;
    if (g_tensor.pipe[k]) return 1;
    static const struct { const uint32_t *words; size_t bytes; uint32_t push; } src[TENSOR_K_N] = {
        [TENSOR_K_DOM] = {k_tensor_dom_cs, sizeof k_tensor_dom_cs, sizeof(tensor_dom_push)},
        [TENSOR_K_EASU] = {k_tensor_easu_cs, sizeof k_tensor_easu_cs, sizeof(tensor_easu_push)},
    };
    if (!g_tensor.dsl) {
        VkDescriptorSetLayoutBinding b[2]; memset(b, 0, sizeof b);
        b[0].binding = 0; b[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; b[0].descriptorCount = 1; b[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        b[1].binding = 1; b[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; b[1].descriptorCount = 1; b[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutCreateInfo ci; memset(&ci, 0, sizeof ci);
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO; ci.bindingCount = 2; ci.pBindings = b;
        if (vkCreateDescriptorSetLayout(g.d, &ci, NULL, &g_tensor.dsl) != VK_SUCCESS) { g_tensor.dsl = VK_NULL_HANDLE; g_tensor.failed = 1; return 0; }
    }
    if (!g_tensor.layout[k]) {
        VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, src[k].push};
        VkPipelineLayoutCreateInfo ci; memset(&ci, 0, sizeof ci);
        ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO; ci.setLayoutCount = 1; ci.pSetLayouts = &g_tensor.dsl;
        ci.pushConstantRangeCount = 1; ci.pPushConstantRanges = &push;
        if (vkCreatePipelineLayout(g.d, &ci, NULL, &g_tensor.layout[k]) != VK_SUCCESS) { g_tensor.layout[k] = VK_NULL_HANDLE; g_tensor.failed = 1; return 0; }
    }
    if (!g_tensor.mod[k] && !easu_module(src[k].words, src[k].bytes, &g_tensor.mod[k])) { g_tensor.mod[k] = VK_NULL_HANDLE; g_tensor.failed = 1; return 0; }
    VkComputePipelineCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = g_tensor.mod[k]; ci.stage.pName = "main";
    ci.layout = g_tensor.layout[k];
    if (vkCreateComputePipelines(g.d, g_plc, 1, &ci, NULL, &g_tensor.pipe[k]) != VK_SUCCESS) { g_tensor.pipe[k] = VK_NULL_HANDLE; g_tensor.failed = 1; return 0; }
    plc_created();
    return 1;
}

// 一个核：sv 当组合采样读（任意可采样的二维视图），dv 当 RGBA16F 存储图像写；gw x gh 个线程（8 x 8 一组）。
//   前后各一道全屏障：之前的写对它可见、它写的对之后一切读可见（顶替一帧一两次，不值得算精确依赖）。录完把物理命令缓冲上的绑定状态作废（同 easu_compose）
static void tensor_kernel(struct nvn_gpu_cmd_s *c, int k, struct nvn_gpu_view_s *sv, struct nvn_gpu_view_s *dv, const void *push, uint32_t pbytes, uint32_t gw, uint32_t gh) {
    pthread_mutex_lock(&g_easu_mu);
    const int ready = tensor_pipe_locked(k);
    VkPipeline pipe = g_tensor.pipe[k]; VkPipelineLayout layout = g_tensor.layout[k];
    VkSampler samp = ready ? present_sampler_locked(VK_FILTER_NEAREST) : VK_NULL_HANDLE;   // 换域按纹素取、EASU 用 gather：过滤方式都不起作用
    pthread_mutex_unlock(&g_easu_mu);
    if (!ready || !samp) { set_sticky(c, NVN_GPU_E_UNSUPPORTED, "张量核顶替：计算核 %d 建不出", k); return; }
    VkDescriptorSet set;
    if (!alloc_sets(c, &g_tensor.dsl, 1, &set, NULL, 0, 0)) { set_sticky(c, NVN_GPU_E_OOM, "张量核顶替：描述符组分配失败"); return; }   // 不属于任何管线，不进回收（同 easu_compose）
    VkDescriptorImageInfo ii[2]; memset(ii, 0, sizeof ii);
    ii[0].sampler = samp; ii[0].imageView = sv->view; ii[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ii[1].imageView = dv->view; ii[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet wr[2]; memset(wr, 0, sizeof wr);
    for (int i = 0; i < 2; i++) { wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; wr[i].dstSet = set; wr[i].dstBinding = (uint32_t)i; wr[i].descriptorCount = 1; wr[i].pImageInfo = &ii[i]; }
    wr[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    vkUpdateDescriptorSets(g.d, 2, wr, 0, NULL);
    if (c->wb_active) xfer_batch_flush(c);
    if (c->tb_active) tex_batch_flush(c);
    full_barrier(c);
    image_barrier(c, sv->tex, VK_IMAGE_LAYOUT_GENERAL);
    image_barrier(c, dv->tex, VK_IMAGE_LAYOUT_GENERAL);
    vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(c->cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, pbytes, push);
    vkCmdDispatch(c->cb, (gw + 7) / 8, (gh + 7) / 8, 1);
    full_barrier(c);
    cmd_ref(c, sv, REF_VIEW); cmd_ref(c, dv, REF_VIEW);
    es_reset(c); memset(c->dsh_ok, 0, sizeof c->dsh_ok); cmd_desc_invalidate(c, 3); c->desc_point = 0;   // 绑定 / 推常量被这一核改过：下一笔绘制 / 派发全部重发
    __atomic_add_fetch(&g_tensor_runs[k], 1, __ATOMIC_RELAXED);
}

// 两个入口共用的参数核对：sv 可采样的二维单级视图、区域在起始级内；dv 是 RGBA16F、可存储的二维单级视图。不成立置粘滞 ARG 返回 0
static int tensor_args_ok(struct nvn_gpu_cmd_s *c, struct nvn_gpu_view_s *sv, const int32_t sr[4], struct nvn_gpu_view_s *dv, uint32_t *lw, uint32_t *lh) {
    if (c->in_pass) { set_sticky(c, NVN_GPU_E_ORDER, "张量核顶替在通道内"); return 0; }
    if (!sv || !dv || !sv->tex || !dv->tex || !sr) { set_sticky(c, NVN_GPU_E_ARG, "张量核顶替：参数为空"); return 0; }
    if (sv->type != VK_IMAGE_VIEW_TYPE_2D || sv->tex->samples != 1 || !(sv->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) { set_sticky(c, NVN_GPU_E_ARG, "张量核顶替：源不是可采样的单采样二维视图"); return 0; }
    if (dv->type != VK_IMAGE_VIEW_TYPE_2D || dv->levels != 1 || dv->format != VK_FORMAT_R16G16B16A16_SFLOAT || !(dv->usage & VK_IMAGE_USAGE_STORAGE_BIT)) { set_sticky(c, NVN_GPU_E_ARG, "张量核顶替：目标不是可存储的 RGBA16F 二维单级视图"); return 0; }
    uint32_t w = sv->tex->w >> sv->base_level, h = sv->tex->h >> sv->base_level;
    *lw = w ? w : 1; *lh = h ? h : 1;
    if (sr[0] < 0 || sr[1] < 0 || sr[2] <= 0 || sr[3] <= 0 || (uint64_t)sr[0] + (uint64_t)sr[2] > *lw || (uint64_t)sr[1] + (uint64_t)sr[3] > *lh) { set_sticky(c, NVN_GPU_E_ARG, "张量核顶替：源区域越界"); return 0; }
    return 1;
}

void nvn_gpu_tensor_domain(nvn_gpu_cmd ch, nvn_gpu_view src, const int32_t sr[4], nvn_gpu_view dst, int dom) {
    struct nvn_gpu_cmd_s *c = ch;
    if (!c || !rc_is(c->sticky, NVN_GPU_OK)) return;
    struct nvn_gpu_view_s *sv = src, *dv = dst; uint32_t lw, lh;
    if (!tensor_args_ok(c, sv, sr, dv, &lw, &lh)) return;
    uint32_t dw = dv->tex->w >> dv->base_level, dh = dv->tex->h >> dv->base_level;
    if ((dom != 1 && dom != 2) || (uint32_t)sr[2] > dw || (uint32_t)sr[3] > dh) { set_sticky(c, NVN_GPU_E_ARG, "张量核顶替：换域参数不成立（域 %d、区域 %dx%d、目标 %ux%u）", dom, sr[2], sr[3], dw, dh); return; }
    tensor_dom_push p = {{sr[0], sr[1]}, {(uint32_t)sr[2], (uint32_t)sr[3]}, (uint32_t)dom};
    tensor_kernel(c, TENSOR_K_DOM, sv, dv, &p, sizeof p, (uint32_t)sr[2], (uint32_t)sr[3]);
}

void nvn_gpu_easu(nvn_gpu_cmd ch, nvn_gpu_view src, const int32_t sr[4], nvn_gpu_view dst) {
    struct nvn_gpu_cmd_s *c = ch;
    if (!c || !rc_is(c->sticky, NVN_GPU_OK)) return;
    struct nvn_gpu_view_s *sv = src, *dv = dst; uint32_t lw, lh;
    if (!tensor_args_ok(c, sv, sr, dv, &lw, &lh)) return;
    uint32_t dw = dv->tex->w >> dv->base_level, dh = dv->tex->h >> dv->base_level;
    if (!dw) dw = 1;
    if (!dh) dh = 1;
    // 常量同 easu_compose（不翻转、目标起点 0）：输出像素中心 → 源存储坐标，源区域起点折进 con0
    tensor_easu_push p; memset(&p, 0, sizeof p);
    const float fw = (float)lw, fh = (float)lh, kx = (float)sr[2] / (float)dw, ky = (float)sr[3] / (float)dh;
    p.con[0][0] = kx; p.con[0][1] = ky;
    p.con[0][2] = (float)sr[0] + 0.5f * kx - 0.5f; p.con[0][3] = (float)sr[1] + 0.5f * ky - 0.5f;
    p.con[1][0] = 1.0f / fw; p.con[1][1] = 1.0f / fh; p.con[1][2] = 1.0f / fw; p.con[1][3] = -1.0f / fh;
    p.con[2][0] = -1.0f / fw; p.con[2][1] = 2.0f / fh; p.con[2][2] = 1.0f / fw; p.con[2][3] = 2.0f / fh;
    p.con[3][1] = 4.0f / fh;
    p.dst_size[0] = dw; p.dst_size[1] = dh;
    tensor_kernel(c, TENSOR_K_EASU, sv, dv, &p, sizeof p, dw, dh);
}


// ---------- NVN2 DLSS 时域超分（回放 rp_dlss.inc；nvn_backend.h nvn_gpu_dlss_params / nvn_gpu_dlss_temporal）----------
// 一个计算核（dlss_temporal.comp，空间核同 FSR1 EASU）：0..3 组合采样读当前色 / 深度 / 运动向量 / 上一帧历史，4 存 RGBA16F 写本帧结果与深度。
// 全部最近点采样（历史双线性在核内 texelFetch 手工做）；推常量 128 字节恰为 Vulkan 保证下限。管线随 g_easu_mu 建、easu_close 放。
#include "nvn_vk_dlss_spv.h"
static struct {
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkShaderModule mod;
    VkPipeline pipe;
    int failed;
} g_dlss_pipe;
// 自研时域核 GPU 时间（诊断）：一对时间戳包住 EASU + 历史重投影，隔帧非阻塞回读。
static struct {
    VkQueryPool pool;
    double period_ns;
    int inited;
    uint32_t slot;
    uint64_t sum_ns, n;
} g_dlss_q;
static void dlss_q_init_locked(void) {
    if (g_dlss_q.inited) return;
    g_dlss_q.inited = 1;
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(g.phys, &pp);
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nq, NULL);
    if (!nq) return;
    VkQueueFamilyProperties *qf = calloc(nq, sizeof *qf);
    if (!qf) return;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nq, qf);
    uint32_t bits = 0;
    for (uint32_t i = 0; i < nq; i++) if (qf[i].timestampValidBits > bits) bits = qf[i].timestampValidBits;
    free(qf);
    if (!bits || pp.limits.timestampPeriod <= 0.0f) return;
    VkQueryPoolCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    ci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    ci.queryCount = EASU_QSLOTS * 2u;
    if (vkCreateQueryPool(g.d, &ci, NULL, &g_dlss_q.pool) != VK_SUCCESS) { g_dlss_q.pool = VK_NULL_HANDLE; return; }
    g_dlss_q.period_ns = (double)pp.limits.timestampPeriod;
}
static void dlss_fail_locked(const char *why) {
    if (!g_dlss_pipe.failed) nvn_plat_log(NVN_PLAT_LOG_RED, "dlss", why);
    g_dlss_pipe.failed = 1;
}
static void dlss_close_locked(void) {
    if (g_dlss_q.pool) vkDestroyQueryPool(g.d, g_dlss_q.pool, NULL);
    memset(&g_dlss_q, 0, sizeof g_dlss_q);
    if (g_dlss_pipe.pipe) vkDestroyPipeline(g.d, g_dlss_pipe.pipe, NULL);
    if (g_dlss_pipe.layout) vkDestroyPipelineLayout(g.d, g_dlss_pipe.layout, NULL);
    if (g_dlss_pipe.mod) vkDestroyShaderModule(g.d, g_dlss_pipe.mod, NULL);
    if (g_dlss_pipe.dsl) vkDestroyDescriptorSetLayout(g.d, g_dlss_pipe.dsl, NULL);
    memset(&g_dlss_pipe, 0, sizeof g_dlss_pipe);
}
typedef struct {
    float con[4][4];
    float depth_map[4];
    float motion_map[4];
    float motion_norm[4];
    float mv_scale[2];
    float pre_exposure;
    uint32_t flags;
} dlss_temporal_push;
_Static_assert(sizeof(dlss_temporal_push) == 128, "push constant layout must match dlss_temporal.comp");
// 调用者持 g_easu_mu
static int dlss_temporal_pipe_locked(void) {
    if (g_dlss_pipe.failed) return 0;
    if (g_dlss_pipe.pipe) return 1;
    if (!g_dlss_pipe.dsl) {
        VkDescriptorSetLayoutBinding b[5]; memset(b, 0, sizeof b);
        for (int i = 0; i < 4; i++) {
            b[i].binding = (uint32_t)i; b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            b[i].descriptorCount = 1; b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        b[4].binding = 4; b[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; b[4].descriptorCount = 1; b[4].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutCreateInfo ci; memset(&ci, 0, sizeof ci);
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO; ci.bindingCount = 5; ci.pBindings = b;
        if (vkCreateDescriptorSetLayout(g.d, &ci, NULL, &g_dlss_pipe.dsl) != VK_SUCCESS) { g_dlss_pipe.dsl = VK_NULL_HANDLE; dlss_fail_locked("DLSS 时域超分核：描述符组布局建不出（Vulkan 设备错误）"); return 0; }
    }
    if (!g_dlss_pipe.layout) {
        VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dlss_temporal_push)};
        VkPipelineLayoutCreateInfo ci; memset(&ci, 0, sizeof ci);
        ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO; ci.setLayoutCount = 1; ci.pSetLayouts = &g_dlss_pipe.dsl;
        ci.pushConstantRangeCount = 1; ci.pPushConstantRanges = &push;
        if (vkCreatePipelineLayout(g.d, &ci, NULL, &g_dlss_pipe.layout) != VK_SUCCESS) { g_dlss_pipe.layout = VK_NULL_HANDLE; dlss_fail_locked("DLSS 时域超分核：管线布局建不出（Vulkan 设备错误）"); return 0; }
    }
    if (!g_dlss_pipe.mod && !easu_module(k_dlss_temporal_cs, sizeof k_dlss_temporal_cs, &g_dlss_pipe.mod)) { g_dlss_pipe.mod = VK_NULL_HANDLE; dlss_fail_locked("DLSS 时域超分核：着色器模块建不出（驱动拒绝 SPIR-V）"); return 0; }
    VkComputePipelineCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = g_dlss_pipe.mod; ci.stage.pName = "main";
    ci.layout = g_dlss_pipe.layout;
    if (vkCreateComputePipelines(g.d, g_plc, 1, &ci, NULL, &g_dlss_pipe.pipe) != VK_SUCCESS) { g_dlss_pipe.pipe = VK_NULL_HANDLE; dlss_fail_locked("DLSS 时域超分核：计算管线建不出（设备可能不支持 RGBA16F 存储图像写）"); return 0; }
    plc_created();
    return 1;
}

int nvn_gpu_dlss_temporal(nvn_gpu_cmd ch, nvn_gpu_view color, nvn_gpu_view depth, nvn_gpu_view motion,
                         nvn_gpu_view hist_in, nvn_gpu_view hist_out, const nvn_gpu_dlss_params *pp) {
    struct nvn_gpu_cmd_s *c = ch;
    if (!c || !rc_is(c->sticky, NVN_GPU_OK) || !pp) return 0;
    if (c->in_pass) { set_sticky(c, NVN_GPU_E_ORDER, "DLSS 时域超分在通道内"); return 0; }
    struct nvn_gpu_view_s *sv[5] = {color, depth, motion, hist_in, hist_out};
    for (int i = 0; i < 4; i++) {
        if (!sv[i] || !sv[i]->tex) { set_sticky(c, NVN_GPU_E_ARG, "DLSS 时域超分：输入 %d 为空", i); return 0; }
        if (sv[i]->type != VK_IMAGE_VIEW_TYPE_2D || sv[i]->tex->samples != 1 || !(sv[i]->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) {
            set_sticky(c, NVN_GPU_E_ARG, "DLSS 时域超分：输入 %d 不是可采样的单采样二维视图", i); return 0;
        }
    }
    struct nvn_gpu_view_s *ho = hist_out;
    if (!ho || !ho->tex || ho->type != VK_IMAGE_VIEW_TYPE_2D || ho->levels != 1 || ho->format != VK_FORMAT_R16G16B16A16_SFLOAT || !(ho->usage & VK_IMAGE_USAGE_STORAGE_BIT)) {
        set_sticky(c, NVN_GPU_E_ARG, "DLSS 时域超分：目标不是可存储的 RGBA16F 二维单级视图"); return 0;
    }
    uint32_t hiw = hist_in->tex->w >> hist_in->base_level, hih = hist_in->tex->h >> hist_in->base_level;
    uint32_t how = ho->tex->w >> ho->base_level, hoh = ho->tex->h >> ho->base_level;
    if (hiw != how || hih != hoh || !pp->dst_w || !pp->dst_h || pp->dst_w > how || pp->dst_h > hoh) {
        set_sticky(c, NVN_GPU_E_ARG, "DLSS 时域超分：输出 %ux%u / 目标 %ux%u / 历史 %ux%u 不匹配", pp->dst_w, pp->dst_h, how, hoh, hiw, hih);
        return 0;
    }
    // 四个输入矩形在当前级内
    for (int i = 0; i < 3; i++) {
        struct nvn_gpu_view_s *v = sv[i];
        uint32_t tw = v->tex->w >> v->base_level, th = v->tex->h >> v->base_level;
        const int32_t *r = pp->color_rect; if (i == 1) r = pp->depth_rect; else if (i == 2) r = pp->motion_rect;
        if (r[0] < 0 || r[1] < 0 || r[2] <= 0 || r[3] <= 0 || (uint64_t)r[0] + (uint64_t)r[2] > tw || (uint64_t)r[1] + (uint64_t)r[3] > th) {
            set_sticky(c, NVN_GPU_E_ARG, "DLSS 时域超分：输入 %d 矩形不成立", i); return 0;
        }
    }
    if (!pp->in_w || !pp->in_h) { set_sticky(c, NVN_GPU_E_ARG, "DLSS 时域超分：输入内容尺寸为 0"); return 0; }

    pthread_mutex_lock(&g_easu_mu);
    const int ready = dlss_temporal_pipe_locked();
    if (ready) dlss_q_init_locked();
    VkPipeline pipe = g_dlss_pipe.pipe; VkPipelineLayout layout = g_dlss_pipe.layout;
    VkSampler samp = ready ? present_sampler_locked(VK_FILTER_NEAREST) : VK_NULL_HANDLE;
    VkQueryPool qp = g_dlss_q.pool;
    const uint32_t qs = g_dlss_q.slot % EASU_QSLOTS;
    pthread_mutex_unlock(&g_easu_mu);
    if (!ready || !samp || !pipe) return 0;   // 不置粘滞：调用方回落到纯空间 EASU
    if (qp && g_dlss_q.slot > 0) {
        const uint32_t prev = (g_dlss_q.slot + EASU_QSLOTS - 1u) % EASU_QSLOTS;
        uint64_t r[2] = {0, 0};
        if (vkGetQueryPoolResults(g.d, qp, prev * 2u, 2, sizeof r, r, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && r[1] > r[0]) {
            g_dlss_q.sum_ns += (uint64_t)((double)(r[1] - r[0]) * g_dlss_q.period_ns);
            if (++g_dlss_q.n >= 300) {
                char b[280];
                snprintf(b, sizeof b, "自研时域 GPU 时间（近 %llu 帧平均，%ux%u → %ux%u）：%.3f 毫秒（只含 EASU + 历史重投影，不含上屏 blit）",
                         (unsigned long long)g_dlss_q.n, pp->in_w, pp->in_h, pp->dst_w, pp->dst_h,
                         (double)g_dlss_q.sum_ns / (double)g_dlss_q.n / 1e6);
                nvn_plat_log(NVN_PLAT_LOG_INFO, "gpu", b);
                g_dlss_q.sum_ns = 0; g_dlss_q.n = 0;
            }
        }
    }
    VkDescriptorSet set;
    if (!alloc_sets(c, &g_dlss_pipe.dsl, 1, &set, NULL, 0, 0)) { set_sticky(c, NVN_GPU_E_OOM, "DLSS 时域超分：描述符组分配失败"); return 0; }
    VkDescriptorImageInfo ii[5]; memset(ii, 0, sizeof ii);
    for (int i = 0; i < 4; i++) { ii[i].sampler = samp; ii[i].imageView = sv[i]->view; ii[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL; }
    ii[4].imageView = ho->view; ii[4].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet wr[5]; memset(wr, 0, sizeof wr);
    for (int i = 0; i < 5; i++) {
        wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; wr[i].dstSet = set; wr[i].dstBinding = (uint32_t)i; wr[i].descriptorCount = 1; wr[i].pImageInfo = &ii[i];
        wr[i].descriptorType = i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    }
    vkUpdateDescriptorSets(g.d, 5, wr, 0, NULL);

    dlss_temporal_push p; memset(&p, 0, sizeof p);
    const float cw = (float)(sv[0]->tex->w >> sv[0]->base_level), chh = (float)(sv[0]->tex->h >> sv[0]->base_level);
    const uint32_t dtw = sv[1]->tex->w >> sv[1]->base_level, dth = sv[1]->tex->h >> sv[1]->base_level;
    const uint32_t mtw = sv[2]->tex->w >> sv[2]->base_level, mth = sv[2]->tex->h >> sv[2]->base_level;
    const float dstw = (float)pp->dst_w, dsth = (float)pp->dst_h;
    const float kx = (float)pp->color_rect[2] / dstw, ky = (float)pp->color_rect[3] / dsth;
    const float jx_host = pp->jitter[0] * (float)pp->color_rect[2] / (float)pp->in_w;
    const float jy_host = pp->jitter[1] * (float)pp->color_rect[3] / (float)pp->in_h;
    p.con[0][0] = kx; p.con[0][1] = ky;
    p.con[0][2] = (float)pp->color_rect[0] + 0.5f * kx - 0.5f + jx_host;
    p.con[0][3] = (float)pp->color_rect[1] + 0.5f * ky - 0.5f + jy_host;
    p.con[1][0] = 1.0f / cw; p.con[1][1] = 1.0f / chh; p.con[1][2] = 1.0f / cw; p.con[1][3] = -1.0f / chh;
    p.con[2][0] = -1.0f / cw; p.con[2][1] = 2.0f / chh; p.con[2][2] = 1.0f / cw; p.con[2][3] = 2.0f / chh;
    p.con[3][1] = 4.0f / chh;
    const float djx = pp->jitter[0] * (float)pp->depth_rect[2] / (float)pp->in_w;
    const float djy = pp->jitter[1] * (float)pp->depth_rect[3] / (float)pp->in_h;
    p.depth_map[0] = (float)pp->depth_rect[2] / (dstw * (float)dtw);
    p.depth_map[1] = (float)pp->depth_rect[3] / (dsth * (float)dth);
    p.depth_map[2] = ((float)pp->depth_rect[0] + djx) / (float)dtw;
    p.depth_map[3] = ((float)pp->depth_rect[1] + djy) / (float)dth;
    const float mjx = pp->jitter[0] * (float)pp->motion_rect[2] / (float)pp->in_w;
    const float mjy = pp->jitter[1] * (float)pp->motion_rect[3] / (float)pp->in_h;
    p.motion_map[0] = (float)pp->motion_rect[2] / (dstw * (float)mtw);
    p.motion_map[1] = (float)pp->motion_rect[3] / (dsth * (float)mth);
    p.motion_map[2] = ((float)pp->motion_rect[0] + mjx) / (float)mtw;
    p.motion_map[3] = ((float)pp->motion_rect[1] + mjy) / (float)mth;
    p.motion_norm[0] = (float)pp->in_w; p.motion_norm[1] = (float)pp->in_h;
    p.mv_scale[0] = pp->mv_scale[0]; p.mv_scale[1] = pp->mv_scale[1];
    p.pre_exposure = pp->pre_exposure;
    p.flags = pp->flags;

    if (c->wb_active) xfer_batch_flush(c);
    if (c->tb_active) tex_batch_flush(c);
    full_barrier(c);
    for (int i = 0; i < 5; i++) image_barrier(c, sv[i]->tex, VK_IMAGE_LAYOUT_GENERAL);
    if (qp) {
        vkCmdResetQueryPool(c->cb, qp, qs * 2u, 2);
        vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, qs * 2u);
    }
    vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(c->cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    vkCmdDispatch(c->cb, (pp->dst_w + 7) / 8, (pp->dst_h + 7) / 8, 1);
    full_barrier(c);
    if (qp) {
        vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, qs * 2u + 1u);
        g_dlss_q.slot++;
    }
    for (int i = 0; i < 5; i++) cmd_ref(c, sv[i], REF_VIEW);
    es_reset(c); memset(c->dsh_ok, 0, sizeof c->dsh_ok); cmd_desc_invalidate(c, 3); c->desc_point = 0;
    return 1;
}
