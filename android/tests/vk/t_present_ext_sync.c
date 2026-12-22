// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 上屏外部同步（nvn_gpu_present_ext_sync / nvn_gpu_present_ext_done_fd）在真 Vulkan（lavapipe + validation）上的两条兜底：
//   完成方向：要了完成 fd 却拿不出（设备没有 SYNC_FD 信号量 / 导出失败）时，取完成 fd 回 -1 之前合成段必须已做完
//     （判据：合成段栅栏被后端等到成功，且本夹具故意把这次等待拖慢 150 ms，没等就回 -1 必定抓得到）。
//   等待方向：同步 fd 导入不了（没有扩展 / 这一次导入失败）时，提交合成段之前必须在主机上等到它发出
//     （判据：合成段的 vkQueueSubmit 时刻不早于另一线程 150 ms 后写管道让 fd 可读的时刻）。
// 源图用普通贴图：外部队列族取得 / 交还只在导入原生缓冲时做，Linux 上没有那种缓冲，这里只核同步次序。
#include "nvn_backend.h"
#include "vk_die.h"
#include "vk_device.h"
#include "nvn_plat_vk.h"
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static nvn_gpu_err error;
static struct s2a_vk_device device;
static nvn_gpu_view source;
static unsigned cases, failures;
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "fixture failure line %d: %s (%s)\n", __LINE__, #x, error.why); s2a_vk_die(2); } } while (0)
#define GPU(x) REQUIRE(nvn_gpu_ok(x))

static void sleep_150ms(void) { struct timespec t = {0, 150000000}; while (nanosleep(&t, &t)) {} }
static uint64_t mono_ns(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

const char *const *nvn_plat_vk_instance_exts(uint32_t *n) {
    static const char *const exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME};
    *n = 2; return exts;
}
VkResult nvn_plat_vk_surface_create(VkInstance i, void *native, VkSurfaceKHR *out) {
    (void)native; *out = VK_NULL_HANDLE;
    PFN_vkCreateHeadlessSurfaceEXT create = (PFN_vkCreateHeadlessSurfaceEXT)vkGetInstanceProcAddr(i, "vkCreateHeadlessSurfaceEXT");
    if (!create) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkHeadlessSurfaceCreateInfoEXT ci = {0}; ci.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
    return create(i, &ci, NULL, out);
}
int nvn_plat_window_size(void *native, uint32_t *w, uint32_t *h) { (void)native; *w = 320; *h = 180; return 1; }
void nvn_plat_safepoint(void) {}
int nvn_plat_flag(const char *name, int dflt) {
    if (!strcmp(name, "nvk_dq")) return 0;          // 提交都在调用线程：下面按「上屏里第一次带栅栏的提交」认合成段
    if (!strcmp(name, "nvk_pipe_cache")) return 0;
    return dflt;
}
#include "../s2a_test_log.h"
void nvn_plat_log(int level, const char *cls, const char *text) {
    (void)level; s2a_test_logf("[%s] %s\n", cls ? cls : "", text ? text : "");
}
static void done_cb(void *u, const nvn_gpu_done *d) { (void)u; (void)d; }

// ---- 认合成段：arm 之后第一次带栅栏的提交就是它（上屏里只有这一次提交）----
static int armed;
static VkFence present_fence;
static _Atomic int present_fence_done;
static uint64_t present_submit_ns;
extern __typeof__(vkQueueSubmit) __real_vkQueueSubmit;
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) {
    if (armed && f) { armed = 0; present_fence = f; present_fence_done = 0; present_submit_ns = mono_ns(); }
    return __real_vkQueueSubmit(q, n, si, f);
}
// 后端完成线程等合成段栅栏时先拖 150 ms：取完成 fd 那一步要是没等段做完就回 -1，这时 present_fence_done 一定还是 0
extern __typeof__(vkWaitForFences) __real_vkWaitForFences;
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkWaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t) {
    const int ours = present_fence && n == 1 && f[0] == present_fence;
    if (ours && !present_fence_done) sleep_150ms();
    VkResult r = __real_vkWaitForFences(d, n, f, all, t);
    if (ours && r == VK_SUCCESS) present_fence_done = 1;
    return r;
}
// 信号量 fd 两个入口换成可控失败的包装（后端按名字取一次就缓存，所以包装一直在、按开关决定失败还是转真函数）
static int fail_import, fail_export, export_minus1;
static VkResult last_get_rc = VK_NOT_READY; static int last_get_fd = -2;   // 最近一次真导出：返回码与驱动给的 fd
static PFN_vkImportSemaphoreFdKHR real_import;
static PFN_vkGetSemaphoreFdKHR real_get;
static VKAPI_ATTR VkResult VKAPI_CALL fake_import(VkDevice d, const VkImportSemaphoreFdInfoKHR *i) {
    if (fail_import || !real_import) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    return real_import(d, i);
}
static VKAPI_ATTR VkResult VKAPI_CALL fake_get(VkDevice d, const VkSemaphoreGetFdInfoKHR *i, int *fd) {
    if (fail_export || !real_get) return VK_ERROR_TOO_MANY_OBJECTS;
    last_get_rc = real_get(d, i, fd);
    last_get_fd = *fd;
    if (export_minus1 && last_get_rc == VK_SUCCESS && *fd >= 0) { close(*fd); *fd = -1; }   // 仿驱动回「已发出」的 -1
    return last_get_rc;
}
extern __typeof__(vkGetDeviceProcAddr) __real_vkGetDeviceProcAddr;
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL __wrap_vkGetDeviceProcAddr(VkDevice d, const char *name) {
    if (!strcmp(name, "vkImportSemaphoreFdKHR")) { real_import = (PFN_vkImportSemaphoreFdKHR)__real_vkGetDeviceProcAddr(d, name); return (PFN_vkVoidFunction)fake_import; }
    if (!strcmp(name, "vkGetSemaphoreFdKHR")) { real_get = (PFN_vkGetSemaphoreFdKHR)__real_vkGetDeviceProcAddr(d, name); return (PFN_vkVoidFunction)fake_get; }
    return __real_vkGetDeviceProcAddr(d, name);
}

// ---- 等待方向的 fd：管道读端，另一线程 150 ms 后写一个字节让它可读 ----
struct writer { int fd; uint64_t at; };
static void *write_later(void *p) {
    struct writer *w = p;
    sleep_150ms();
    w->at = mono_ns();
    const char b = 1;
    // 负对照里后端已提前关掉读端：写会失败（SIGPIPE 已忽略），这里不判，判据只看提交时刻
    if (write(w->fd, &b, 1) != 1) w->at = mono_ns();
    return NULL;
}

static void result(const char *name, int ok, const char *detail) {
    cases++; failures += !ok;
    printf("present-ext-sync case=%s ok=%d %s\n", name, ok, detail);
}

// 一帧：取图 → 挂外部同步 → 上屏 → 取完成 fd
static int one_frame(nvn_gpu_surface s, int wait_fd, int want_done) {
    nvn_gpu_drawable dr = {0};
    GPU(nvn_gpu_drawable_acquire(s, 5000000000ull, NULL, &dr, &error));
    nvn_gpu_present_ext_sync(s, wait_fd, want_done);
    nvn_gpu_present_desc p = {0}; p.src = source; p.filter = 1;
    armed = 1;
    GPU(nvn_gpu_present(s, &dr, &p, 1, NULL, NULL, &error));
    armed = 0;
    REQUIRE(present_fence);
    return nvn_gpu_present_ext_done_fd(s);
}

static void done_case(nvn_gpu_surface s, const char *name) {
    const int fd = one_frame(s, -1, 1);
    const int seen = present_fence_done;
    char d[96]; snprintf(d, sizeof d, "done_fd=%d segment_done_at_return=%d", fd, seen);
    result(name, fd == -1 && seen == 1, d);
    if (fd >= 0) close(fd);
}
static void wait_case(nvn_gpu_surface s, const char *name) {
    int p[2]; REQUIRE(pipe(p) == 0);
    struct writer w = {p[1], 0};
    pthread_t th; REQUIRE(pthread_create(&th, NULL, write_later, &w) == 0);
    const int fd = one_frame(s, p[0], 0);   // 读端所有权交给后端
    REQUIRE(pthread_join(th, NULL) == 0);
    close(p[1]);
    const long long lead_us = ((long long)present_submit_ns - (long long)w.at) / 1000;
    char d[96]; snprintf(d, sizeof d, "submit_minus_signal_us=%lld done_fd=%d", lead_us, fd);
    result(name, present_submit_ns >= w.at && fd == -1, d);
    if (fd >= 0) close(fd);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    char why[256] = {0};
    REQUIRE(!s2a_vk_device_create(&device, why, sizeof why));
    const int has_fd = device.external_semaphore_fd_enabled;
    nvn_gpu_open_desc desc = {0}; desc.host_device = &device; desc.app_label = "present-ext-sync-test";
    GPU(nvn_gpu_open(&desc, &error));
    nvn_gpu_tex_desc td = {0}; td.d.target = NVN_TEXTURE_TARGET_2D; td.d.format = NVN_FORMAT_RGBA8;
    td.d.width = 64; td.d.height = 64; td.d.depth = 1; td.d.levels = 1;
    td.usage = NVN_GPU_TEX_SAMPLED | NVN_GPU_TEX_RENDER | NVN_GPU_TEX_CPU_UPLOAD;
    nvn_gpu_tex tex = NULL; GPU(nvn_gpu_tex_create(&td, &tex, &error));
    GPU(nvn_gpu_view_create(tex, NULL, &source, &error));
    static unsigned char pixels[64 * 64 * 4];
    memset(pixels, 0x80, sizeof pixels);
    nvn_gpu_cmd cmd = NULL; GPU(nvn_gpu_cmd_begin(NULL, &cmd, &error));
    nvn_gpu_tex_upload(cmd, tex, 0, 0, NULL, pixels, 64 * 4, sizeof pixels);
    GPU(nvn_gpu_cmd_commit(cmd, 1, done_cb, NULL, &error));
    GPU(nvn_gpu_fence_wait(1, S2A_TEST_FENCE_NS, &error));
    nvn_gpu_surface s = NULL;
    GPU(nvn_gpu_surface_attach((void *)1, &s, &error));

    // 完成方向
    device.external_semaphore_fd_enabled = 0;
    done_case(s, "done-no-extension");
    if (has_fd) {
        device.external_semaphore_fd_enabled = 1;
        // 对照：导出走真驱动且必须成功。拿到 fd 就必须发出；驱动回 -1 是规范允许的「信号量已发出」（lavapipe 合成段做得快时就这样），
        //   这时契约同「-1 = 已做完」：取完成 fd 返回前合成段必须已做完（与导不出时同一条主机等待）
        last_get_rc = VK_NOT_READY; last_get_fd = -2;
        const int fd = one_frame(s, -1, 1);
        const int seen = present_fence_done;
        struct pollfd pf = {fd, POLLIN, 0};
        const int fired = fd >= 0 && poll(&pf, 1, 5000) == 1;
        char d[128]; snprintf(d, sizeof d, "export_rc=%d export_fd=%s done_fd_valid=%d fired=%d segment_done_at_return=%d",
                              (int)last_get_rc, last_get_fd >= 0 ? "valid" : last_get_fd == -1 ? "-1" : "none", fd >= 0, fired, seen);
        result("done-exported", last_get_rc == VK_SUCCESS && (fd >= 0 ? fired : seen == 1), d);
        if (fd >= 0) close(fd);
        export_minus1 = 1; done_case(s, "done-export-minus1"); export_minus1 = 0;   // 导出成功但回 -1：照「已做完」，返回前必须等到合成段
        fail_export = 1; done_case(s, "done-export-fails"); fail_export = 0;
    }
    // 等待方向
    device.external_semaphore_fd_enabled = 0;
    wait_case(s, "wait-no-extension");
    device.external_semaphore_fd_enabled = 1;   // 让后端走导入那条路；包装让导入失败（不建可导出信号量，所以没有扩展也合法）
    fail_import = 1; wait_case(s, "wait-import-fails"); fail_import = 0;
    device.external_semaphore_fd_enabled = has_fd;

    GPU(nvn_gpu_surface_detach(s, 5000000000ull, &error));
    nvn_gpu_view_release(source); nvn_gpu_tex_release(tex);
    GPU(nvn_gpu_close(S2A_TEST_FENCE_NS, &error));
    REQUIRE(!s2a_vk_device_destroy(&device, 1));
    printf("present-ext-sync semaphore_fd=%d cases=%u failures=%u\n", has_fd, cases, failures);
    return failures ? 1 : 0;
}
