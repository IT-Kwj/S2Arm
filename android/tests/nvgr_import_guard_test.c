// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// nvgr_import_guard.c 宿主单测：假的游戏原函数模拟导入成功 / 失败不写输出 / 写了输出又失败，输出槽预先填栈上残值。
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int32_t s2a_nvgr_import_guard(const void *surfaces, uint64_t count, uint64_t *out);
void *s2a_nvgr_import_guard_entry(uint64_t original);

// 宿主测试：反向调用就是直接调；切栈桩原样返回
uint64_t s2a_android_vk_guest_callback(void *function, const uint64_t args[6]) {
    return (uint64_t)(int64_t)((int32_t (*)(uint64_t, uint64_t, uint64_t))function)(args[0], args[1], args[2]);
}
void *sw_xstack_wrap(const char *name, void *fn) { (void)name; return fn; }
static int g_hooks;
void s2a_host_write_hook(uint64_t address, uint64_t length) { (void)address; if (length == 8) g_hooks++; }
void s2a_mem_guest_split(uint64_t *lo, uint64_t *len, uint64_t *alo, uint64_t *alen, uint64_t *phys) {
    *lo = 0; *len = 512ull << 20; *alo = 0; *alen = 0; *phys = 4096ull << 20;
}

#define GARBAGE 0xffffffff000003fbull   // 崩溃那局 NvBlit 收到的输出值形态
static int32_t g_rc; static int g_write; static uint64_t g_seen_in;
static int32_t fake_import(uint64_t surfaces, uint64_t count, uint64_t out) {
    (void)surfaces; (void)count;
    g_seen_in = *(uint64_t *)(uintptr_t)out;
    if (g_write) *(uint64_t *)(uintptr_t)out = 0x1234500;
    return g_rc;
}
static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

int main(void) {
    CHECK(s2a_nvgr_import_guard_entry(0) == NULL);
    int32_t (*guard)(const void *, uint64_t, uint64_t *) =
        (int32_t (*)(const void *, uint64_t, uint64_t *))s2a_nvgr_import_guard_entry((uint64_t)(uintptr_t)fake_import);
    CHECK(guard == s2a_nvgr_import_guard);
    CHECK(s2a_nvgr_import_guard_entry((uint64_t)(uintptr_t)fake_import) == (void *)s2a_nvgr_import_guard);   // 同一定义再解析：照接
    CHECK(s2a_nvgr_import_guard_entry((uint64_t)(uintptr_t)main) == NULL);   // 不同定义：不接
    uint8_t surf[88] = {0}; uint32_t hmem = 7; memcpy(surf + 24, &hmem, 4);
    uint64_t out;

    // 成功：输出是原函数写的句柄
    out = GARBAGE; g_rc = 0; g_write = 1;
    CHECK(guard(surf, 1, &out) == 0); CHECK(out == 0x1234500);
    CHECK(g_seen_in == 0);   // 调原函数前输出已置空

    // 失败 -12、没写输出：调用方拿到空，不是残值
    out = GARBAGE; g_rc = -12; g_write = 0;
    CHECK(guard(surf, 1, &out) == -12); CHECK(out == 0);

    // 写了输出又回失败（-22）：也必须为空
    out = GARBAGE; g_rc = -22; g_write = 1;
    CHECK(guard(surf, 1, &out) == -22); CHECK(out == 0);

    CHECK(g_hooks >= 4);   // 宿主写客体内存前都报了写
    if (failures) { fprintf(stderr, "%d 项失败\n", failures); return 1; }
    puts("nvgr_import_guard: 11 项断言全过");
    return 0;
}
