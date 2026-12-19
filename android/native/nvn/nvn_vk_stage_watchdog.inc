// SPDX-License-Identifier: Apache-2.0
// Included after the recorder counters. Driver callers never wait for the observer or read a clock.
enum nvk_stage { WD_SUBMIT = 1, WD_RECORD, WD_COMPILE, WD_END_RECORD };
#if defined(S2A_ANDROID_DEBUG_ENV) || defined(S2A_STAGE_STALL_MS)
#include <fcntl.h>
#include <poll.h>
#ifndef S2A_STAGE_STALL_MS
#define S2A_STAGE_STALL_MS 5000
#endif
enum { WD_SLOTS = 32, WD_KIND_MASK = 7, DQ_OBS_WATCH = 2u };
_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2 && ATOMIC_INT_LOCK_FREE == 2, "watchdog markers must be lock-free");
typedef _Atomic unsigned long long *stage_mark;
static _Atomic unsigned long long wd_slots[WD_SLOTS];
static _Atomic unsigned wd_overflow, wd_visibility = 1;
static int wd_pipe[2];
static pthread_t wd_observer;

// The low bits describe a currently occupied slot. The upper bits change on each
// acquisition, even when the same worker makes two consecutive identical calls.
static __attribute__((noinline)) stage_mark stage_enter_active(enum nvk_stage kind) {
    for (int i = 0; i < WD_SLOTS; ++i) {
        unsigned long long old = atomic_load_explicit(&wd_slots[i], memory_order_relaxed);
        if (!(old & WD_KIND_MASK) && atomic_compare_exchange_strong_explicit(
                &wd_slots[i], &old, old + WD_KIND_MASK + 1 + kind, memory_order_relaxed, memory_order_relaxed))
            return &wd_slots[i];
    }
    atomic_fetch_add_explicit(&wd_overflow, 1, memory_order_relaxed);
    return NULL;
}
static inline stage_mark stage_enter(enum nvk_stage kind) {
    return __builtin_expect(dq_observers() & DQ_OBS_WATCH, 0) ? stage_enter_active(kind) : NULL;
}
static inline void stage_leave(stage_mark mark) {
    if (mark) atomic_fetch_and_explicit(mark, ~(unsigned long long)WD_KIND_MASK, memory_order_relaxed);
}
void nvn_vk_stage_foreground(int visible) {
    unsigned old = atomic_load(&wd_visibility);
    while ((old & 1) != (unsigned)!!visible &&
           !atomic_compare_exchange_weak(&wd_visibility, &old, old + 1)) {}
}

static void *stage_observe(void *unused) {
    (void)unused;
    struct sample { unsigned long long mark; uint64_t progress, since; int reported; };
    struct sample samples[WD_SLOTS] = {0};
    struct pollfd stop = {.fd = wd_pipe[0], .events = POLLIN};
    unsigned epoch = 0;
    for (;;) {
        // Closing the write end wakes shutdown immediately; no Vulkan or replay lock participates.
        int rc = poll(&stop, 1, S2A_STAGE_STALL_MS < 1000 ? S2A_STAGE_STALL_MS / 2 + 1 : 500);
        if (rc < 0 && errno == EINTR) continue;
        if (rc != 0) break;
        unsigned visible = atomic_load(&wd_visibility);
        if (epoch != visible) { memset(samples, 0, sizeof samples); epoch = visible; }
        if (!(visible & 1)) continue;
        struct timespec ts;
        if (clock_gettime(CLOCK_MONOTONIC, &ts)) continue;
        uint64_t now = (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        for (int i = 0; i < WD_SLOTS; ++i) {
            unsigned long long mark = atomic_load_explicit(&wd_slots[i], memory_order_relaxed);
            unsigned kind = mark & WD_KIND_MASK;
            uint64_t progress = kind == WD_RECORD ? atomic_load_explicit(&g_dq_rd, memory_order_relaxed) : 0;
            struct sample *s = &samples[i];
            if (mark != s->mark || progress != s->progress) {
                *s = (struct sample){.mark = mark, .progress = progress, .since = now};
                continue;
            }
            if (!kind || s->reported || now - s->since < S2A_STAGE_STALL_MS) continue;
            const char *stage = kind == WD_SUBMIT ? "submit" : kind == WD_COMPILE ? "compile" : "record";
            unsigned op = atomic_load_explicit(&g_dq_cur_op, memory_order_relaxed);
            char line[224];
            snprintf(line, sizeof line, "stage=%s slot=%d call=%llu observed_ms=%llu op=%s untracked=%u",
                     stage, i, mark >> 3, (unsigned long long)(now - s->since),
                     kind == WD_RECORD && op < OP_N ? g_dq_names[op] : "-",
                     atomic_load_explicit(&wd_overflow, memory_order_relaxed));
            if (mark != atomic_load(&wd_slots[i]) || visible != atomic_load(&wd_visibility) ||
                (kind == WD_RECORD && progress != atomic_load(&g_dq_rd))) continue;
            nvn_plat_log(NVN_PLAT_LOG_WARN, "stage-watchdog", line);
            s->reported = 1;
        }
    }
    return NULL;
}

static void stage_watch_open(void) {
    if (!nvn_plat_flag("nvk_stage_watchdog", 0)) return;
    if (pipe(wd_pipe) == 0) {
        if (fcntl(wd_pipe[0], F_SETFD, FD_CLOEXEC) != -1 && fcntl(wd_pipe[1], F_SETFD, FD_CLOEXEC) != -1 &&
            pthread_create(&wd_observer, NULL, stage_observe, NULL) == 0) {
            atomic_store(&wd_overflow, 0);
            atomic_fetch_or(&g_dq_observers, DQ_OBS_WATCH);
            return;
        }
        close(wd_pipe[0]);
        close(wd_pipe[1]);
    }
    nvn_plat_log(NVN_PLAT_LOG_RED, "stage-watchdog", "阶段观察线程启动失败");
}
static void stage_watch_close(void) {
    if (!(atomic_fetch_and(&g_dq_observers, ~DQ_OBS_WATCH) & DQ_OBS_WATCH)) return;
    close(wd_pipe[1]);
    pthread_join(wd_observer, NULL);
    close(wd_pipe[0]);
}

// 建管线的外层名：后端带驱动侧对象计数时（backend_vulkan_objcount.inc 定义 NVK_PIPE_COUNTED）外层名归计数层持有、经 NVK_*PIPE_OUTER 选最外层，
//   这里把阶段包装挂成最外层、里面调计数包装（链 = 阶段 → 计数 → 驱动）；单独包含本文件时阶段包装直接接管两个名字、里面调驱动
#ifdef NVK_PIPE_COUNTED
#define STAGE_NEXT_COMPUTE oc_vkCreateComputePipelines
#define STAGE_NEXT_GRAPHICS oc_vkCreateGraphicsPipelines
#else
#define STAGE_NEXT_COMPUTE vkCreateComputePipelines
#define STAGE_NEXT_GRAPHICS vkCreateGraphicsPipelines
#endif
static VKAPI_ATTR VkResult VKAPI_CALL stage_compute(VkDevice d, VkPipelineCache cache, uint32_t count,
        const VkComputePipelineCreateInfo *info, const VkAllocationCallbacks *alloc, VkPipeline *out) {
    stage_mark mark = stage_enter(WD_COMPILE);
    VkResult result = STAGE_NEXT_COMPUTE(d, cache, count, info, alloc, out);
    stage_leave(mark);
    return result;
}
static VKAPI_ATTR VkResult VKAPI_CALL stage_graphics(VkDevice d, VkPipelineCache cache, uint32_t count,
        const VkGraphicsPipelineCreateInfo *info, const VkAllocationCallbacks *alloc, VkPipeline *out) {
    stage_mark mark = stage_enter(WD_COMPILE);
    VkResult result = STAGE_NEXT_GRAPHICS(d, cache, count, info, alloc, out);
    stage_leave(mark);
    return result;
}
#ifdef NVK_PIPE_COUNTED
#define NVK_GPIPE_OUTER stage_graphics
#define NVK_CPIPE_OUTER stage_compute
#else
#define vkCreateGraphicsPipelines stage_graphics
#define vkCreateComputePipelines stage_compute
#endif
#else
enum { DQ_OBS_WATCH = 0u };
typedef int stage_mark;
#define stage_enter_active(kind) 0
#define stage_enter(kind) 0
#define stage_leave(mark) ((void)(mark))
#define stage_watch_open() ((void)0)
#define stage_watch_close() ((void)0)
#endif
