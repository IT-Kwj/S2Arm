// SPDX-License-Identifier: Apache-2.0
// Hold a real driver boundary. Only a report emitted while the caller is still
// inside that boundary counts. The driver then executes and we check the bytes.
#define main backend_fixture_main
#define nvn_plat_flag fixture_flag
#define nvn_plat_log fixture_log
#define __wrap_vkCreateComputePipelines fixture_create_compute
#include "t_backend_vk.c"
#undef __wrap_vkCreateComputePipelines
#undef main
#undef nvn_plat_flag
#undef nvn_plat_log

enum blocked_call { IDLE, SUBMIT, RECORD, COMPILE, STAGES };
static const char *const stage_name[] = {"idle", "submit", "record", "compile"};
static int monitoring, hitch;
int nvn_vk_dbg_dq_hitch_on(void);
static _Atomic int background;
static _Atomic int armed, held, reached[STAGES], reports[STAGES], unexpected;
static PFN_vkCmdFillBuffer real_fill;
void nvn_vk_stage_foreground(int visible) __attribute__((weak));

static void pause_ms(long ms) {
    struct timespec rest = {.tv_sec = ms / 1000, .tv_nsec = ms % 1000 * 1000000};
    while (nanosleep(&rest, &rest) < 0 && errno == EINTR) {}
}

static void hold_once(int stage) {
    int expected = stage;
    if (!atomic_compare_exchange_strong(&armed, &expected, IDLE)) return;
    atomic_store(&held, stage);
    atomic_fetch_add(&reached[stage], 1);
    pause_ms(750);
    atomic_store(&held, IDLE);
}

int nvn_plat_flag(const char *name, int fallback) {
    if (!strcmp(name, "nvk_stage_watchdog")) return monitoring;
    if (!strcmp(name, "nvk_hitch_log")) return hitch;
    if (!strcmp(name, "nvk_dq")) return 1;
    return fixture_flag(name, fallback);
}

void nvn_plat_log(int level, const char *cls, const char *message) {
    if (cls && !strcmp(cls, "stage-watchdog") && message) {
        int stage = atomic_load(&held);
        char token[48];
        snprintf(token, sizeof token, "stage=%s ", stage_name[stage]);
        if (stage && !atomic_load(&background) && strstr(message, token)) atomic_fetch_add(&reports[stage], 1);
        else atomic_fetch_add(&unexpected, 1);
    }
    fixture_log(level, cls, message);
}

extern __typeof__(vkQueueSubmit) __real_vkQueueSubmit;
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    hold_once(SUBMIT);
    return __real_vkQueueSubmit(q, n, s, f);
}

VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkCreateComputePipelines(VkDevice d, VkPipelineCache cache, uint32_t n,
        const VkComputePipelineCreateInfo *info, const VkAllocationCallbacks *a, VkPipeline *pipes) {
    hold_once(COMPILE);
    return fixture_create_compute(d, cache, n, info, a, pipes);
}

static VKAPI_ATTR void VKAPI_CALL hold_fill(VkCommandBuffer cb, VkBuffer dst, VkDeviceSize offset,
                                             VkDeviceSize size, uint32_t pattern) {
    hold_once(RECORD);
    real_fill(cb, dst, offset, size, pattern);
}

extern __typeof__(vkGetDeviceProcAddr) __real_vkGetDeviceProcAddr;
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL __wrap_vkGetDeviceProcAddr(VkDevice d, const char *name) {
    PFN_vkVoidFunction fn = __real_vkGetDeviceProcAddr(d, name);
    if (!fn || strcmp(name, "vkCmdFillBuffer")) return fn;
    real_fill = (PFN_vkCmdFillBuffer)fn;
    return (PFN_vkVoidFunction)hold_fill;
}

_Static_assert(__builtin_types_compatible_p(__typeof__(&__wrap_vkQueueSubmit), PFN_vkQueueSubmit), "submit ABI");
_Static_assert(__builtin_types_compatible_p(__typeof__(&__wrap_vkCreateComputePipelines), PFN_vkCreateComputePipelines), "compile ABI");
_Static_assert(__builtin_types_compatible_p(__typeof__(&__wrap_vkGetDeviceProcAddr), PFN_vkGetDeviceProcAddr), "lookup ABI");
_Static_assert(__builtin_types_compatible_p(__typeof__(&hold_fill), PFN_vkCmdFillBuffer), "record ABI");

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    monitoring = !strcmp(argv[1], "--on") || !strcmp(argv[1], "--both");
    hitch = !strcmp(argv[1], "--hitch") || !strcmp(argv[1], "--both");
    char why[256] = {0};
    if (s2a_vk_device_create(&g_dev, why, sizeof why)) return 2;
    printf("device: %s\n", g_dev.properties.deviceName);
    g_desc = (nvn_gpu_open_desc){.host_device=&g_dev,.app_label="stage-watchdog"};
    if (!open_backend()) return 2;
    CHECK(nvn_vk_dbg_dq_hitch_on() == hitch, "watchdog and hitch flags independent on open");
    atomic_store(&armed, COMPILE);
    nvn_gpu_layout layout = {0};
    nvn_gpu_shader shader = NULL;
    CHECK(mk_cpipe(argv[2], "identity.comp", &layout, &shader) != NULL, "real compute pipeline");
    nvn_gpu_buf buf = make_buf(64, NVN_GPU_MEM_SHARED, NULL);
    if (!buf) return 2;
    nvn_gpu_err err = {0};
    for (unsigned i = 1; i <= 3; i++) {
        if (i == 3) {
            atomic_store(&background, 1);
            if (nvn_vk_stage_foreground) nvn_vk_stage_foreground(0);
        }
        nvn_gpu_cmd cmd = begin_cmd();
        atomic_store(&armed, i == 1 ? RECORD : SUBMIT);
        nvn_gpu_fill_buf(cmd, buf, 0, 64, i);
        CHECK(OK(nvn_gpu_cmd_commit(cmd, i, on_done, NULL, &err)) &&
              OK(nvn_gpu_fence_wait(i, S2A_TEST_FENCE_NS, &err)), "submit and retire: %s", err.why);
        const uint32_t *mapped = (const uint32_t *)buf_cpu(buf);
        for (unsigned word = 0; word < 16; ++word) CHECK(mapped[word] == i, "filled word %u", word);
    }
    if (nvn_vk_stage_foreground) nvn_vk_stage_foreground(1);
    atomic_store(&background, 0);
    pause_ms(350); // Idle recorder and idle submitter.
    for (int stage = SUBMIT; stage < STAGES; ++stage) {
        printf("stage=%s enabled=%d injected=%d live_reports=%d\n", stage_name[stage], monitoring,
               atomic_load(&reached[stage]), atomic_load(&reports[stage]));
        CHECK(reached[stage] == (stage == SUBMIT ? 2 : 1) && reports[stage] == monitoring, "live report for %s", stage_name[stage]);
    }
    CHECK(!unexpected, "wrong stage, late report, or idle report");
    nvn_gpu_buf_release(buf, NULL, NULL);
    if (shader) nvn_gpu_shader_release(shader);
    CHECK(OK(nvn_gpu_close(S2A_TEST_FENCE_NS, &err)), "close: %s", err.why);
    CHECK(nvn_vk_dbg_dq_hitch_on() == hitch, "watchdog close preserves hitch");
    CHECK(!s2a_vk_device_destroy(&g_dev, 1), "destroy");
    return g_fail ? 1 : 0;
}
