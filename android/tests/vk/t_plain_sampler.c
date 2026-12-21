// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
#define main backend_fixture_main
#include "t_backend_vk.c"
#undef main

// 记录实际创建和写到描述符的句柄；所有调用照常交给校验层和驱动。
static struct { VkSampler handle; VkBool32 compare; VkFilter mag, min; } observed[16];
static unsigned created;
static int recording;
static VkSampler bound;

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSampler(VkDevice d, const VkSamplerCreateInfo *ci,
        const VkAllocationCallbacks *alloc, VkSampler *s) {
    PFN_vkCreateSampler real = (PFN_vkCreateSampler)vkGetDeviceProcAddr(d, "vkCreateSampler");
    VkResult rc = real(d, ci, alloc, s);
    if (rc == VK_SUCCESS && recording && created < 16) {
        observed[created].handle = *s;
        observed[created].compare = ci->compareEnable;
        observed[created].mag = ci->magFilter;
        observed[created].min = ci->minFilter;
        created++;
    }
    return rc;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL __real_vkGetDeviceProcAddr(VkDevice d, const char *name);
VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(VkDevice d, uint32_t n, const VkWriteDescriptorSet *w,
        uint32_t copies, const VkCopyDescriptorSet *copy) {
    PFN_vkUpdateDescriptorSets real = (PFN_vkUpdateDescriptorSets)__real_vkGetDeviceProcAddr(d, "vkUpdateDescriptorSets");
    for (uint32_t i = 0; i < n; i++)
        if (recording && w[i].descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && w[i].dstBinding == 0)
            bound = w[i].pImageInfo->sampler;
    real(d, n, w, copies, copy);
}

// DQ（nvn_vk_dq.inc）经 vkGetDeviceProcAddr 取 vkUpdateDescriptorSets，DQ=0 也不走链接期符号；按名把它指回上面的拦截，
//   不然 bound 一直是空、compare_bit 恒 -1（#2718 在 contract-sim 15 档各红 5 条的根因）
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL __wrap_vkGetDeviceProcAddr(VkDevice d, const char *name) {
    if (name && !strcmp(name, "vkUpdateDescriptorSets")) return (PFN_vkVoidFunction)vkUpdateDescriptorSets;
    return __real_vkGetDeviceProcAddr(d, name);
}

static int compare_bit(void) {
    for (unsigned i = 0; i < created; i++)
        if (bound && observed[i].handle == bound) return (int)observed[i].compare;
    return -1;
}
static VkFilter bound_mag(void) {
    for (unsigned i = 0; i < created; i++)
        if (bound && observed[i].handle == bound) return observed[i].mag;
    return VK_FILTER_MAX_ENUM;
}
static VkFilter bound_min(void) {
    for (unsigned i = 0; i < created; i++)
        if (bound && observed[i].handle == bound) return observed[i].min;
    return VK_FILTER_MAX_ENUM;
}
int main(int argc, char **argv) {
    if (argc != 2) return 64;
    g_d32f_nofilter = getenv("S2A_TEST_D32F_NOFILTER") && *getenv("S2A_TEST_D32F_NOFILTER") == '1';
    char why[256] = {0};
    if (s2a_vk_device_create(&g_dev, why, sizeof why)) { fprintf(stderr, "%s\n", why); return 2; }
    printf("device: %s\n", g_dev.properties.deviceName);
    g_desc.host_device = &g_dev;
    g_desc.app_label = "plain-sampler";
    if (!open_backend()) return 2;
    nvn_gpu_tex t = make_tex(1, 1, NVN_FORMAT_DEPTH32F, NVN_GPU_TEX_CPU_UPLOAD | NVN_GPU_TEX_SAMPLED);
    const float depth = 0.375f;
    nvn_gpu_cmd c = begin_cmd();
    nvn_gpu_tex_upload(c, t, 0, 0, NULL, &depth, sizeof depth, sizeof depth);
    nvn_gpu_err e = {0};
    CHECK(OK(nvn_gpu_cmd_commit(c, 1, on_done, NULL, &e)) && OK(nvn_gpu_fence_wait(1, S2A_TEST_FENCE_NS, &e)), "upload: %s", e.why);
    recording = 1;
    samp_par sp = {0};
    sp.ws = sp.wt = sp.wr = NVN_WRAP_MODE_CLAMP_TO_EDGE;
    sp.cmp_mode = NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE;
    sp.cmp_func = NVN_COMPARE_FUNC_ALWAYS;
    sp.magf = NVN_MAG_FILTER_LINEAR; sp.minf = NVN_MIN_FILTER_LINEAR;
    const int lin_ok = (nvn_gpu_format_caps(NVN_FORMAT_DEPTH32F) & NVN_GPU_FMT_FILTER) != 0;
    printf("plain-sampler: d32f_filter_linear=%d\n", lin_ok);
    CHECK(lin_ok == !g_d32f_nofilter, "D32F FILTER_LINEAR 注入没生效：caps=%d nofilter=%d", lin_ok, g_d32f_nofilter);
    nvn_gpu_samp s = NULL;
    CHECK(OK(nvn_gpu_samp_create(&sp, &s, &e)), "sampler: %s", e.why);
    const unsigned initial = created;
    const float uv[1][2] = {{0.5f, 0.5f}};
    const int shadow[] = {1, 0, 0, 1};
    VkSampler first_plain = VK_NULL_HANDLE;
    for (unsigned i = 0; s && i < 4; i++) {
        float got[4] = {0};
        bound = VK_NULL_HANDLE;
        if (!samp_at_sh(argv[1], shadow[i] ? "samp_shadow.comp" : "samp_at.comp", t, s, uv, 1, got, 2 + i)) continue;
        CHECK(compare_bit() == shadow[i], "bind[%u] expected compare=%d got=%d", i, shadow[i], compare_bit());
        // 比较采样器在深度图上按比较采样（Dref）走原线性比较采样器；深度比较关着的普通采样在没有 FILTER_LINEAR 的设备上必须换最近点。
        CHECK(bound_mag() == (shadow[i] || lin_ok ? VK_FILTER_LINEAR : VK_FILTER_NEAREST) &&
              bound_min() == (shadow[i] || lin_ok ? VK_FILTER_LINEAR : VK_FILTER_NEAREST),
              "bind[%u] filter mag=%d min=%d expect linear=%d", i, (int)bound_mag(), (int)bound_min(), shadow[i] || lin_ok);
        CHECK(got[0] == (shadow[i] ? 1.f : depth), "sample[%u] got=%f", i, got[0]);
        CHECK(created == initial + (i != 0), "lazy sampler count[%u] initial=%u now=%u", i, initial, created);
        if (i == 1) first_plain = bound;
        if (i == 2) CHECK(bound == first_plain, "plain sampler was not reused");
    }
    nvn_gpu_samp plain = NULL;
    sp.cmp_mode = NVN_COMPARE_MODE_NONE;
    CHECK(OK(nvn_gpu_samp_create(&sp, &plain, &e)), "non-compare sampler: %s", e.why);
    const unsigned before = created;
    float value[4] = {0};
    bound = VK_NULL_HANDLE;
    if (plain && samp_at_sh(argv[1], "samp_at.comp", t, plain, uv, 1, value, 6)) {
        CHECK(value[0] == depth && compare_bit() == 0, "non-compare control pixel or descriptor wrong");
        CHECK(created == before, "non-compare sampler allocated another variant");
    }
    // 实际 Vulkan 设备已启用该能力；仅对后端收紧能力档，检查普通采样不会走 texel 的拒绝分支。
    VkBool32 write_cap = g_dev.core_features.shaderStorageImageWriteWithoutFormat;
    CHECK(write_cap, "fixture device must enable StorageImageWriteWithoutFormat");
    if (write_cap && plain) {
        g_dev.core_features.shaderStorageImageWriteWithoutFormat = VK_FALSE;
        int sampled = samp_at_sh(argv[1], "samp_unused_cap.comp", t, plain, uv, 1, value, 7);
        g_dev.core_features.shaderStorageImageWriteWithoutFormat = write_cap;
        CHECK(sampled && value[0] == depth, "a plain sample without texel bindings was rejected by the texel capability gate");
    }
    recording = 0;
    nvn_gpu_samp_release(plain);
    nvn_gpu_samp_release(s);
    nvn_gpu_tex_release(t);
    CHECK(OK(nvn_gpu_close(S2A_TEST_FENCE_NS, &e)), "close: %s", e.why);
    s2a_vk_device_destroy(&g_dev, 1);
    printf("plain-sampler: failures=%d\n", g_fail);
    return g_fail != 0;
}
