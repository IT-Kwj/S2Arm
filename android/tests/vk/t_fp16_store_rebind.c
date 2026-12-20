// SPDX-License-Identifier: Apache-2.0
// A formatless CS drives both views through the same base compute pipeline.
#include <stdbool.h>
#define main backend_fixture_main
#define nvn_plat_log backend_fixture_log
#include "t_backend_vk.c"
#undef nvn_plat_log
#undef main

static unsigned variants;
int nvn_gpu_vk_test_half_store(int rewrite);

void nvn_plat_log(int level, const char *cls, const char *text) {
    if (cls && !strcmp(cls, "fp16-store")) variants++;
    backend_fixture_log(level, cls, text);
}

static const uint32_t input_bits[] = {
    0x477fe000, 0x477ff000, 0x4788b800, 0xc788b800,
    0x7f800000, 0xff800000, 0x7fc00000, 0x80000000,
};

static void check_half(nvn_gpu_buf out) {
    const uint16_t expected[] = {0x7bff, 0x7bff, 0x7bff, 0xfbff, 0x7c00, 0xfc00, 0x7e00, 0x8000};
    const void *mapped = buf_cpu(out);
    CHECK(mapped, "half readback is mapped");
    if (!mapped) return;
    uint16_t bits[sizeof expected / sizeof *expected];
    memcpy(bits, mapped, sizeof bits);
    for (unsigned lane = 0; lane < sizeof expected / sizeof *expected; lane++) {
        const int match = lane == 6 ? (bits[lane] & 0x7fffu) > 0x7c00u : bits[lane] == expected[lane];
        CHECK(match, "half lane %u: expected %04x -> %04x", lane, expected[lane], bits[lane]);
    }
}

static void check_float(nvn_gpu_buf out) {
    const void *mapped = buf_cpu(out);
    CHECK(mapped, "float readback is mapped");
    if (!mapped) return;
    uint32_t bits[sizeof input_bits / sizeof *input_bits];
    memcpy(bits, mapped, sizeof bits);
    for (unsigned lane = 0; lane < sizeof input_bits / sizeof *input_bits; lane++) {
        const int match = lane == 6 ? (bits[lane] & 0x7fffffffu) > 0x7f800000u : bits[lane] == input_bits[lane];
        CHECK(match, "float lane %u: expected %08x -> %08x", lane, input_bits[lane], bits[lane]);
    }
}

static void test_dispatch(nvn_gpu_pipe pipe, nvn_gpu_buf input, unsigned half_mask, uint64_t signal) {
    nvn_gpu_tex textures[2];
    nvn_gpu_view views[2];
    nvn_gpu_buf readbacks[2];
    nvn_gpu_binding bindings[3] = {
        {.ent = 0, .cls = NVN_GPU_RES_SSBO, .u.b = {.buf = input, .len = sizeof input_bits}},
    };
    for (unsigned i = 0; i < 2; i++) {
        const bool half = (half_mask >> i) & 1u;
        const unsigned format = half ? NVN_FORMAT_RGBA16F : NVN_FORMAT_RGBA32F;
        textures[i] = make_tex_3d_levels(1, 1, 2, 1, format, NVN_GPU_TEX_STORAGE);
        views[i] = make_view(textures[i]);
        readbacks[i] = make_buf(half ? 16 : 32, NVN_GPU_MEM_SHARED, NULL);
        bindings[i + 1] = (nvn_gpu_binding){.ent = i + 1, .cls = NVN_GPU_RES_IMAGE, .u.view = views[i]};
    }
    nvn_gpu_cmd cmd = begin_cmd();
    nvn_gpu_set_pipe(cmd, pipe);
    nvn_gpu_bind(cmd, NVN_GPU_SH_CS, bindings, 3);
    nvn_gpu_dispatch(cmd, pipe, 1, 1, 1, NULL, 0);
    for (unsigned i = 0; i < 2; i++) {
        const uint64_t bytes = (half_mask >> i) & 1u ? 8 : 16;
        for (unsigned slice = 0; slice < 2; slice++)
            nvn_gpu_copy_tex_buf(cmd, textures[i], 0, slice, NULL, readbacks[i], slice * bytes, bytes, bytes);
    }
    nvn_gpu_err err = {0};
    nvn_gpu_rc rc = nvn_gpu_cmd_commit(cmd, signal, on_done, NULL, &err);
    if (OK(rc)) rc = nvn_gpu_fence_wait(signal, S2A_TEST_FENCE_NS, &err);
    CHECK(OK(rc), "dispatch mask=%u signal=%llu: %d %s", half_mask, (unsigned long long)signal, rc.code, err.why);
    for (unsigned i = 0; i < 2; i++) {
        if (OK(rc)) {
            if ((half_mask >> i) & 1u) check_half(readbacks[i]);
            else check_float(readbacks[i]);
        }
        nvn_gpu_buf_release(readbacks[i], NULL, NULL);
        nvn_gpu_view_release(views[i]);
        nvn_gpu_tex_release(textures[i]);
    }
}

int main(int argc, char **argv) {
    if (argc != 2) return 64;
    char why[256];
    if (s2a_vk_device_create(&g_dev, why, sizeof why)) {
        fprintf(stderr, "device: %s\n", why);
        return 1;
    }
    printf("device: %s\n", g_dev.properties.deviceName);
    CHECK(g_dev.core_features.shaderStorageImageWriteWithoutFormat, "formatless writes must be enabled");
    if (g_fail) return 1;
    g_desc = (nvn_gpu_open_desc){.host_device = &g_dev, .app_label = "fp16-store-rebind"};
    if (!open_backend()) return 1;
    // 自测结论与改写前的实际写出一致：自测说「本来就钳」时不改写也必须读出有限端点（check_half），说「出无穷」时改写必须生效
    const int probed = nvn_gpu_vk_test_half_store(-1);
    printf("probe: rewrite=%d\n", probed);
    nvn_gpu_vk_test_half_store(1);   // 改写这条路在哪台设备上都要走到
    const nvn_gpu_layout_ent entries[] = {
        {.binding = 0, .cls = NVN_GPU_RES_SSBO, .access = NVN_GPU_ACC_R, .count = 1, .stages = 1u << NVN_GPU_SH_CS},
        {.binding = 1, .cls = NVN_GPU_RES_IMAGE, .access = NVN_GPU_ACC_W, .count = 1, .stages = 1u << NVN_GPU_SH_CS},
        {.binding = 2, .cls = NVN_GPU_RES_IMAGE, .access = NVN_GPU_ACC_W, .count = 1, .stages = 1u << NVN_GPU_SH_CS},
    };
    const nvn_gpu_layout layout = {.ent = entries, .nent = 3};
    nvn_gpu_shader shader = NULL;
    nvn_gpu_pipe pipe = mk_cpipe(argv[1], "fp16_store_rebind", &layout, &shader);
    if (!pipe) return 1;
    nvn_gpu_buf input = make_buf(sizeof input_bits, NVN_GPU_MEM_SHARED, input_bits);
    const unsigned flags[] = {1, 2, 0, 1, 3, 3};
    const unsigned expected_variants[] = {1, 2, 2, 2, 3, 3};
    for (unsigned i = 0; i < sizeof flags / sizeof *flags; i++) {
        test_dispatch(pipe, input, flags[i], i + 1);
        CHECK(variants == expected_variants[i], "variants for mask %u: expected %u -> %u", flags[i], expected_variants[i], variants);
    }
    nvn_gpu_buf_release(input, NULL, NULL);
    nvn_gpu_shader_release(shader);
    nvn_gpu_err err = {0};
    CHECK(OK(nvn_gpu_close(S2A_TEST_FENCE_NS, &err)), "close %s", err.why);
    if (!probed) {   // 设备本来就钳：不改写的着色器一条变体都不建，读数照样对。另开会话：同会话里同内容的着色器是同一个对象，前面带改写的那份还在
        if (!open_backend()) return 1;
        CHECK(!nvn_gpu_vk_test_half_store(-1), "second open probes the same device");
        input = make_buf(sizeof input_bits, NVN_GPU_MEM_SHARED, input_bits);
        pipe = mk_cpipe(argv[1], "fp16_store_rebind", &layout, &shader);
        CHECK(pipe, "plain pipeline");
        if (pipe) test_dispatch(pipe, input, 3, 1);
        CHECK(variants == 3, "no variant without rewrite: expected 3 -> %u", variants);
        nvn_gpu_buf_release(input, NULL, NULL);
        nvn_gpu_shader_release(shader);
        CHECK(OK(nvn_gpu_close(S2A_TEST_FENCE_NS, &err)), "second close %s", err.why);
    }
    CHECK(!s2a_vk_device_destroy(&g_dev, 1), "destroy device");
    printf("fp16-store-rebind: failures=%d variants=%u\n", g_fail, variants);
    return g_fail ? 1 : 0;
}
