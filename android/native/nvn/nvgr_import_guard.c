// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 直连档唯一按游戏 SDK 函数名接管的入口：nvgr_import_nvrmsurface（游戏 sdk 的 gralloc 句柄导入）。
//
// 为什么例外：别处的约定是不按 SDK 函数名 / 地址接管（direct_callback.c、guest_window_crop.c）。这个函数在直连档下
//   只做一件事：把宿主 nvnTextureGetNvRmSurfaceNVX 给出的 NvRmSurface 导成 native handle（经 NvMap GetId / FromId），
//   而且只在成功时写输出。一款游戏的电影库（nn::mm，SfNvnUtil::GetNativeHandleFromTexture）不查返回值，失败时把
//   输出槽里的栈上残值当句柄交给 NvBlit，偶发崩在 sdk nvgr_get_surfaces。宿主没有别的位置能在调用方用到输出之前拦住。
// 做什么：调用前把输出置空，调游戏原函数，失败时保证输出仍为空（NvBlit 对空目标走拒绝分支、不解引用：丢一帧视频拷贝，
//   不崩），并打一行：返回值、对应出口、hMem、输出写没写、当时游戏堆。成功不打（每个视频缓冲都来导一次）。
// 这是止血：导入为什么失败要另行根修到「导入不失败」，本文件的日志行就是定因的读数。
// 只在选择事务冻结为直连时由 s2a_direct_lookup 接上（direct_session.c）；按名字接、对所有用这个库的游戏一样生效。
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int32_t s2a_nvgr_import_guard(const void *surfaces, uint64_t count, uint64_t *out);
void *s2a_nvgr_import_guard_entry(uint64_t original);

// 只在游戏运行时形态有实体（同 guest_window_crop.c）：诊断形态没有运行时（切栈桩、客体反向调用），入口回空，不接管
#if defined(S2A_ANDROID_GAME_RUNTIME) || defined(S2A_NVGR_GUARD_TEST)
#if !defined(S2A_NVGR_GUARD_TEST)
#include <android/log.h>
#endif

extern uint64_t s2a_android_vk_guest_callback(void *function, const uint64_t args[6]);
extern void *sw_xstack_wrap(const char *name, void *fn);
extern void s2a_host_write_hook(uint64_t address, uint64_t length);
// runtime/src/svc_mem.c：本局游戏堆（svc SetHeapSize 已设的长度）与物理内存；不链 svc_mem.c 的构建为空，记「堆未读」
extern void s2a_mem_guest_split(uint64_t *heap_lo, uint64_t *heap_len, uint64_t *alias_lo, uint64_t *alias_len,
                                uint64_t *phys) __attribute__((weak));

static _Atomic uintptr_t g_original;
static _Atomic unsigned long long g_calls, g_failures;

// sdk 里导入的失败出口（gralloc perform 命令 2，读码见 PR 正文）：-22 参数校验（含 NvRmMemGetSize(hMem) 小于面大小、
//   面大小为 0）；-12 分配失败（native_handle_create、malloc、NvOsAlloc）或 NvRmMemHandleFromId 失败（宿主 nvdrv 同时有 Warning 行）；
//   其余是注册失败回的错误码
static const char *exit_name(int32_t rc) {
    return rc == -22 ? "参数校验不过（含 hMem 大小不足）" : rc == -12 ? "分配失败或 FromId 失败" : "注册失败";
}

static void report(const char *text) {
    fprintf(stderr, "[s2a] %s\n", text);
#if !defined(S2A_NVGR_GUARD_TEST)
    __android_log_print(ANDROID_LOG_WARN, "S2Arm", "[s2a] %s", text);
#endif
}

int32_t s2a_nvgr_import_guard(const void *surfaces, uint64_t count, uint64_t *out) {
    uintptr_t original = atomic_load_explicit(&g_original, memory_order_acquire);
    if (out) { s2a_host_write_hook((uint64_t)(uintptr_t)out, sizeof *out); *out = 0; }
    uint64_t args[6] = {(uint64_t)(uintptr_t)surfaces, count, (uint64_t)(uintptr_t)out, 0, 0, 0};
    int32_t rc = (int32_t)s2a_android_vk_guest_callback((void *)original, args);
    unsigned long long calls = atomic_fetch_add_explicit(&g_calls, 1, memory_order_relaxed) + 1;
    if (!rc) return rc;
    uint64_t written = out ? *out : 0;
    if (out) { s2a_host_write_hook((uint64_t)(uintptr_t)out, sizeof *out); *out = 0; }
    unsigned long long failures = atomic_fetch_add_explicit(&g_failures, 1, memory_order_relaxed) + 1;
    uint32_t hmem = 0;
    if (surfaces) memcpy(&hmem, (const uint8_t *)surfaces + 24, sizeof hmem);   // NvRmSurface.hMem（hle_nvn.c 写在 +24）
    char heap[96] = "堆未读";
    if (s2a_mem_guest_split) {
        uint64_t lo, len, alias_lo, alias_len, phys;
        s2a_mem_guest_split(&lo, &len, &alias_lo, &alias_len, &phys);
        snprintf(heap, sizeof heap, "游戏堆已设 %.1f MB、物理 %.1f MB", len / 1048576.0, phys / 1048576.0);
    }
    char line[400];
    snprintf(line, sizeof line, "【红】nvgr_import_nvrmsurface 失败 %d（%s）：hMem %u，面数 %llu，输出%s（%#llx）已置空；%s；第 %llu 次失败 / 共 %llu 次导入",
             rc, exit_name(rc), hmem, (unsigned long long)count, written ? "被写过" : "没写", (unsigned long long)written, heap,
             failures, calls);
    report(line);
    return rc;
}

// s2a_direct_lookup 在重定位期为导入方调一次：original 是 sdk 里的定义。没找到定义就不接（照原路径，装载器自己报未解析）
void *s2a_nvgr_import_guard_entry(uint64_t original) {
    if (!original) return NULL;
    uintptr_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&g_original, &expected, (uintptr_t)original, memory_order_acq_rel,
                                                 memory_order_acquire) && expected != (uintptr_t)original) {
        char line[200];
        snprintf(line, sizeof line, "【红】nvgr_import_nvrmsurface 两次解析到不同定义 %#llx / %#llx，不接管", (unsigned long long)expected,
                 (unsigned long long)original);
        report(line);
        return NULL;
    }
    static _Atomic int said;
    if (!atomic_exchange_explicit(&said, 1, memory_order_relaxed)) {
        char line[160];
        snprintf(line, sizeof line, "nvgr_import_nvrmsurface 已接管（直连）：失败时输出置空并打一行，原定义 %#llx", (unsigned long long)original);
        report(line);
    }
    return sw_xstack_wrap("nvgr_import_nvrmsurface", (void *)s2a_nvgr_import_guard);
}
#else
int32_t s2a_nvgr_import_guard(const void *surfaces, uint64_t count, uint64_t *out) { (void)surfaces; (void)count; (void)out; return -95; }
void *s2a_nvgr_import_guard_entry(uint64_t original) { (void)original; return NULL; }
#endif
