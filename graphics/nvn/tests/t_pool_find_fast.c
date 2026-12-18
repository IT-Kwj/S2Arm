// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors

#include "nvn_mtl.h"
#include "nvn_plat.h"
#include "nvn_unimpl.h"

#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int rp_pool_find(uint64_t addr, uint64_t len, const uint8_t **mem, uint64_t *size);
uint64_t rp_pool_fast_hits(void);

enum {
    OUTER_SIZE = 4096,
    INNER_OFFSET = 1024,
    INNER_SHORT = 256,
    INNER_LONG = 1024,
    OTHER_SIZE = 2048,
    READER_COUNT = 2,
    READ_ROUNDS = 12000,
    SWAP_ROUNDS = 8000,
};
static uint8_t outer[OUTER_SIZE], other[OTHER_SIZE], swp[INNER_LONG];
// outer 里常驻一个内层池（outer + INNER_OFFSET）：同一片内存只认外层池，内层池里的地址永远答 outer。
// 反复换大小的是另一个独立的池 swp（不与别的池重叠）：快照撕裂读（新起点配旧长度）会把 swp 短池之后的尾区答成 swp。
static _Atomic unsigned ready;
static _Atomic int start;

int rp_hot_own(void) { return 0; }
int nvn_plat_flag(const char *name, int dflt) {
    // 跳过线程内备忘，让查找一定经过全局快照或锁内回退。
    return strcmp(name, "nvk_pool_memo") == 0 ? 0 : dflt;
}
void rp_buf_pool_gone(const void *mem) { (void)mem; }
void nvn_plat_log(int level, const char *cls, const char *text) { (void)level; (void)cls; (void)text; }   // [池重叠] 行（rp_entry.c pool_overlap_report）
uint64_t nvn_unimpl(const char *cls, const char *name, const void *site) {
    (void)site;
    fprintf(stderr, "【红】%s/%s\n", cls, name);
    abort();
}

static void expect_pool(const uint8_t *from, const uint8_t *pool, uint64_t length) {
    const uint8_t *mem = NULL;
    uint64_t size = 0;
    assert(rp_pool_find((uintptr_t)from, 16, &mem, &size));
    assert(mem == pool && size == length);
}

static void *read_pools(void *arg) {
    (void)arg;
    const uint8_t *inner = outer + INNER_OFFSET;
    atomic_fetch_add_explicit(&ready, 1, memory_order_release);
    while (!atomic_load_explicit(&start, memory_order_acquire)) sched_yield();
    for (int i = 0; i < READ_ROUNDS; i++) {
        // 不同稳定池反复替换全局快照。外池始终存在，内池允许两种大小或暂时不存在。
        expect_pool(outer + 16, outer, OUTER_SIZE);
        expect_pool(other + 16, other, OTHER_SIZE);
        expect_pool(inner + 16, outer, OUTER_SIZE);
        const uint8_t *mem = NULL;
        uint64_t size = 0;
        if (rp_pool_find((uintptr_t)(swp + 16), 16, &mem, &size))   // 换池的间隙里暂时不存在
            assert(mem == swp && (size == INNER_SHORT || size == INNER_LONG));
    }
    return NULL;
}

int main(void) {
    const uint8_t *inner = outer + INNER_OFFSET;
    nvn_be_pool_add(outer, sizeof outer);
    nvn_be_pool_add(other, sizeof other);
    nvn_be_pool_add(inner, INNER_LONG);
    expect_pool(inner + 16, outer, OUTER_SIZE);
    nvn_be_pool_add(swp, INNER_LONG);
    expect_pool(swp + INNER_SHORT, swp, INNER_LONG);
    const uint64_t hits = rp_pool_fast_hits();
    expect_pool(swp + INNER_SHORT, swp, INNER_LONG);
    assert(rp_pool_fast_hits() == hits + 1);
    nvn_be_pool_del(swp);
    nvn_be_pool_add(swp, INNER_SHORT);
    // 同址换成短池后，旧快照覆盖的尾区必须查不到。
    assert(!rp_pool_find((uintptr_t)(swp + INNER_SHORT), 16, NULL, NULL));

    pthread_t readers[READER_COUNT];
    for (int i = 0; i < READER_COUNT; i++) assert(pthread_create(&readers[i], NULL, read_pools, NULL) == 0);
    while (atomic_load_explicit(&ready, memory_order_acquire) != READER_COUNT) sched_yield();
    atomic_store_explicit(&start, 1, memory_order_release);
    for (int i = 0; i < SWAP_ROUNDS; i++) {
        nvn_be_pool_del(swp);
        const uint64_t size = i % 2 ? INNER_SHORT : INNER_LONG;
        nvn_be_pool_add(swp, size);
        expect_pool(swp + 16, swp, size);
    }
    for (int i = 0; i < READER_COUNT; i++) assert(pthread_join(readers[i], NULL) == 0);
    nvn_be_pool_del(swp);
    nvn_be_pool_del(inner);
    expect_pool(inner + 16, outer, OUTER_SIZE);
    nvn_be_pool_del(other);
    nvn_be_pool_del(outer);
    assert(!rp_pool_find((uintptr_t)outer, 16, NULL, NULL));
    printf("✓ t_pool_find_fast：%d 读线程，%d 次并发查找，%d 次换池，池身份和长度均正确\n",
           READER_COUNT, READER_COUNT * READ_ROUNDS * 4, SWAP_ROUNDS);
    return 0;
}
