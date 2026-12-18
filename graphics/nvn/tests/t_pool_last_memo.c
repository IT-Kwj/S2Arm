// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
#define main replay_test_main
#include <t_nvn_replay.c>
#undef main

void rp_test_pool_last_counts(unsigned *hits, unsigned *fallback);
static void t_pool_last_memo(void) {
    const uint64_t base = (uint64_t)(uintptr_t)g_pn_arena, big = sizeof g_pn_arena;
    const uint64_t small_off = 0x10000;
    const uint8_t *mem = NULL;
    uint64_t bytes = 0;
    unsigned hits0, hits1, fallback0, fallback1;
    pm_flag(1);
    nvn_be_pool_add(g_pn_arena, big);
    CHECK(rp_pool_find(base + 32, 8, &mem, &bytes) && mem == g_pn_arena && bytes == big);
    rp_test_pool_last_counts(&hits0, &fallback0);
    for (unsigned page = 1; page <= 64; page++) {
        const uint64_t addr = base + 4096 * page + 32;
        CHECK(rp_pool_find(addr, 8, &mem, &bytes) && mem == g_pn_arena && bytes == big);
    }
    rp_test_pool_last_counts(&hits1, &fallback1);
    printf("同池跨页 64 问：最近命中 %u，后级查找 %u\n", hits1 - hits0, fallback1 - fallback0);
    const int cross_page_last = hits1 - hits0 == 64 && fallback1 == fallback0;
    CHECK(cross_page_last);

    // 覆盖回落后仍悬空的最近命中，登记表推进代际便不能再答。
    nvn_be_pool_del(g_pn_arena);
    const int removed_epoch_misses = !rp_pool_find(base + 32, 8, &mem, &bytes);
    CHECK(removed_epoch_misses);
    // 区间守卫（4.6 起同一片字节只认外层池）：嵌套的内层池永远不是答案，不再切断外层池的可答区间，旧构造「大池里套小池」测不到守卫。
    //   改成部分重叠的两个外层池 A = [0, 2·small_off)、P = [small_off, 3·small_off)：重叠段按「起点最大、能整段盖住」答 P。
    //   期望值按登记的区间现算：重叠段 → P；A 独有段 → A；伸出 P 尾、谁也盖不住 → 查不到。
    //   下界（addr >= last->lo）4.6 起恒等于答案池起点，与装得下检查同一条件，是等价变异，已从变异表删去（推导见 dirty_span_memo_mutation_test.py）。
    const uint64_t ov = 2 * small_off;
    nvn_be_pool_add(g_pn_arena, ov);
    nvn_be_pool_add(g_pn_arena + small_off, ov);
    CHECK(rp_pool_find(base + 32, 8, &mem, &bytes) && mem == g_pn_arena && bytes == ov);              // 最近命中 = A，可答区间到 P 起点
    const int nested_upper_bound = rp_pool_find(base + small_off + 32, 8, &mem, &bytes) &&
        mem == g_pn_arena + small_off && bytes == ov;                                                  // 重叠段答 P：不看上界会答成 A
    CHECK(nested_upper_bound);
    CHECK(rp_pool_find(base + small_off + 64, 8, &mem, &bytes) && mem == g_pn_arena + small_off && bytes == ov);   // 最近命中 = P
    const int inner_too_short = !rp_pool_find(base + small_off + ov - 8, 16, &mem, &bytes);           // 起点在 P 里、伸出 P 尾，A 也盖不住：不查长度会答成 P
    CHECK(inner_too_short);
    nvn_be_pool_del(g_pn_arena + small_off);
    nvn_be_pool_del(g_pn_arena);
}

int main(void) {
    t_pool_last_memo();
    if (g_fail) printf("✗ t_pool_last_memo：%d 项不通\n", g_fail);
    else printf("✓ t_pool_last_memo：%d 项检查，0 项红\n", g_checks);
    return g_fail != 0;
}
