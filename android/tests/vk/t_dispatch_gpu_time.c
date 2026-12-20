// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 逐计算派发 GPU 时间（#2774，nvk_diag 的 GPUTIME 位）lavapipe 夹具：真后端（backend_vulkan.c）在每次 vkCmdDispatch 前后各打一个时间戳，
//   段完成时按（着色器摘要、工作组尺寸、变体标记）归拢，每 400 段打一行「GPU 时间（按计算派发，同样这 400 段，共 N 次 X 毫秒）：…」。
// 每段一个命令缓冲、等完再交下一段。期望按交的派发手算（不读实现）：
//   第 0–398 段：派发 4x1x1 两次、8x2x1 一次；第 399 段：派发 2x1x1 130 次（超过单段上限 128，多出的 2 次不计时、不越界）
//   → 400 段一行：共 399×3 + 128 = 1325 次；按尺寸合计 4x1x1 = 798 次、8x2x1 = 399 次、2x1x1 = 128 次；总毫秒 > 0
// 模式（argv[2]）：on = 开 GPUTIME，按上面验；off = nvk_diag 0：不出这一行、照样跑完
// argv: <shader_dir> <on|off> <dq: 0|1>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvn_backend.h"
#include "vk_die.h"
#include "nvn_plat.h"
#include "vk_device.h"
#include "nvn_diag.h"

enum { SEGS = 400, LAST_N = 130, SEG_CAP = 128 };
static int g_on, g_dq_on;
static int lines;
static char g_line[2048];

const char *const *nvn_plat_vk_instance_exts(uint32_t *count) { static const char *exts[1]; *count = 0; return exts; }
VkResult nvn_plat_vk_surface_create(VkInstance instance, void *native, VkSurfaceKHR *out) { (void)instance; (void)native; *out = VK_NULL_HANDLE; return VK_ERROR_EXTENSION_NOT_PRESENT; }
int nvn_plat_window_size(void *native, uint32_t *width, uint32_t *height) { (void)native; (void)width; (void)height; return 0; }
void nvn_plat_safepoint(void) {}
int nvn_plat_flag(const char *name, int dflt) {
    if (!name) return dflt;
    if (!strcmp(name, "nvk_pipe_cache")) return 0;
    if (!strcmp(name, "nvk_diag")) return g_on ? NVN_DIAG_GPUTIME : 0;
    if (!strcmp(name, "nvk_dq")) return g_dq_on;
    return dflt;
}
void nvn_plat_log(int level, const char *cls, const char *text) {
    (void)level;
    if (cls && text && strstr(text, "GPU 时间（按计算派发")) { lines++; snprintf(g_line, sizeof g_line, "%s", text); printf("[%s] %s\n", cls, text); }
}

#define REQUIRE(cond) do { \
    if (!(cond)) { fprintf(stderr, "【红】dispatch-gpu-time fixture failed line %d: %s\n", __LINE__, #cond); return 1; } \
} while (0)
#define GPU(call) do { \
    nvn_gpu_rc rc_ = (call); \
    if (!nvn_gpu_ok(rc_)) { fprintf(stderr, "【红】gpu failed line %d: rc=%d why=%s\n", __LINE__, rc_.code, err.why); return 1; } \
} while (0)

static int load_spv(const char *path, void **buf, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return 0; }
    *buf = malloc((size_t)sz);
    if (!*buf || fread(*buf, 1, (size_t)sz, f) != (size_t)sz) { free(*buf); fclose(f); return 0; }
    fclose(f);
    *len = (size_t)sz;
    return 1;
}
static void on_done(void *user, const nvn_gpu_done *d) { (void)user; (void)d; }

// 一行里同一尺寸（「WxHxD」后跟标记或空格）的次数合计：「…%ux%ux%u[标记] pre=%u：%u次 …」
static unsigned count_dims(const char *line, const char *dims) {
    unsigned total = 0; size_t dl = strlen(dims);
    for (const char *p = strstr(line, dims); p; p = strstr(p + 1, dims)) {
        if (p > line && p[-1] != ' ') continue;                        // 「key=… 」后的空格，避开 14x1x1 这种后缀命中
        if (p[dl] != ' ' && p[dl] != '[') continue;
        const char *c = strstr(p, "：");
        unsigned n = 0;
        if (c && sscanf(c + strlen("："), "%u次", &n) == 1) total += n;
    }
    return total;
}

int main(int argc, char **argv) {
    if (argc != 4) { fprintf(stderr, "usage: %s <shader_dir> <on|off> <dq>\n", argv[0]); return 2; }
    const char *sdir = argv[1], *mode = argv[2];
    if (!strcmp(mode, "on")) g_on = 1; else if (strcmp(mode, "off")) return 2;
    g_dq_on = atoi(argv[3]) != 0;

    char cp[512]; snprintf(cp, sizeof cp, "%s/comp.comp.spv", sdir);
    void *cspv = NULL; size_t clen = 0;
    REQUIRE(load_spv(cp, &cspv, &clen));

    struct s2a_vk_device dev = {0};
    char why[256] = "";
    REQUIRE(s2a_vk_device_create(&dev, why, sizeof why) == 0);
    nvn_gpu_open_desc od = {0};
    od.host_device = &dev;
    nvn_gpu_err err = {0};
    GPU(nvn_gpu_open(&od, &err));

    nvn_gpu_layout_ent ent = {0}; ent.cls = NVN_GPU_RES_SSBO; ent.count = 1;
    ent.stages = 1u << NVN_GPU_SH_CS; ent.access = NVN_GPU_ACC_RW;
    nvn_gpu_layout layout = {0}; layout.nent = 1; layout.ent = &ent;
    nvn_gpu_shader_src src = {.stage = NVN_GPU_SH_CS, .kind = NVN_GPU_BLOB_SPIRV, .blob = cspv, .bytes = clen, .entry = "main", .layout = &layout};
    nvn_gpu_shader cs = NULL;
    GPU(nvn_gpu_shader_load(&src, &cs, &err));
    nvn_gpu_stage_desc sd = {0}; sd.sh = cs;
    nvn_gpu_pipe pipe = NULL;
    GPU(nvn_gpu_cpipe_get(&sd, NVN_GPU_PIPE_SYNC, &pipe, &err));
    uint32_t zero[64] = {0};
    nvn_gpu_buf buf = NULL;
    GPU(nvn_gpu_buf_create(sizeof zero, NVN_GPU_MEM_SHARED, zero, &buf, &err));

    uint64_t signal = 0;
    for (int s = 0; s < SEGS; s++) {
        nvn_gpu_cmd cmd = NULL;
        GPU(nvn_gpu_cmd_begin(NULL, &cmd, &err));
        nvn_gpu_set_pipe(cmd, pipe);
        nvn_gpu_binding b = {0}; b.cls = NVN_GPU_RES_SSBO; b.u.b.buf = buf; b.u.b.len = sizeof zero;
        nvn_gpu_bind(cmd, NVN_GPU_SH_CS, &b, 1);
        if (s < SEGS - 1) {
            nvn_gpu_dispatch(cmd, pipe, 4, 1, 1, NULL, 0);
            nvn_gpu_dispatch(cmd, pipe, 8, 2, 1, NULL, 0);
            nvn_gpu_dispatch(cmd, pipe, 4, 1, 1, NULL, 0);
        } else for (int i = 0; i < LAST_N; i++) nvn_gpu_dispatch(cmd, pipe, 2, 1, 1, NULL, 0);
        GPU(nvn_gpu_cmd_commit(cmd, ++signal, on_done, NULL, &err));
        GPU(nvn_gpu_fence_wait(signal, S2A_TEST_FENCE_NS, &err));
    }
    uint32_t got[64]; memcpy(got, nvn_gpu_buf_cpu(buf), sizeof got);
    nvn_gpu_buf_release(buf, NULL, NULL);
    nvn_gpu_shader_release(cs);
    GPU(nvn_gpu_close(S2A_TEST_FENCE_NS, &err));
    s2a_vk_device_destroy(&dev, 1);
    free(cspv);

    int ok = got[0] == 1 && got[63] == 64;   // 派发真跑了（comp.comp 写 v[i] = i + 1）
    if (!ok) fprintf(stderr, "【红】计算派发没写出结果：v[0]=%u v[63]=%u（期望 1 / 64）\n", got[0], got[63]);
    if (!g_on) {
        const int off_ok = lines == 0;
        if (!off_ok) fprintf(stderr, "【红】nvk_diag 关着却出了 %d 行按计算派发的读数\n", lines);
        ok &= off_ok;
        printf("dispatch-gpu-time mode=off dq=%d lines=%d %s\n", g_dq_on, lines, ok ? "ok" : "FAIL");
        return ok ? 0 : 1;
    }
    const unsigned expect_total = (SEGS - 1) * 3 + SEG_CAP, e4 = (SEGS - 1) * 2, e8 = SEGS - 1, e2 = SEG_CAP;
    unsigned long long total = 0; double total_ms = -1;
    const char *head = strstr(g_line, "共 ");
    if (head) sscanf(head, "共 %llu 次 %lf 毫秒", &total, &total_ms);
    const unsigned n4 = count_dims(g_line, "4x1x1"), n8 = count_dims(g_line, "8x2x1"), n2 = count_dims(g_line, "2x1x1");
    const int on_ok = lines == 1 && total == expect_total && total_ms > 0 && n4 == e4 && n8 == e8 && n2 == e2;
    if (!on_ok)
        fprintf(stderr, "【红】按计算派发：%d 行、共 %llu 次 %.3f 毫秒、4x1x1 %u 次、8x2x1 %u 次、2x1x1 %u 次（期望 1 行、共 %u 次 > 0 毫秒、%u / %u / %u 次）\n",
                lines, total, total_ms, n4, n8, n2, expect_total, e4, e8, e2);
    ok &= on_ok;
    printf("dispatch-gpu-time mode=on dq=%d lines=%d total=%llu ms=%.3f 4x1x1=%u 8x2x1=%u 2x1x1=%u %s\n",
           g_dq_on, lines, total, total_ms, n4, n8, n2, ok ? "ok" : "FAIL");
    return ok ? 0 : 1;
}
