// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 沿用回放用例的池、脏页日志和后端替身，生产代码另编，不把替身的固定页大小折进解析路径。
#define main replay_fixture_main
#include "t_nvn_replay.c"
#undef main
#include <time.h>

#ifdef COUNT_WORK
extern unsigned test_formats, test_page_sizes;
static void verify(void) {
    p_bind_vattr a = {.n = NVN_VATTR_MAX};
    for (int i = 0; i < a.n; i++) a.st[i] = (uint32_t)i << 8 | 0x19;
    rp_state_reset();
    rp_state_op(OP_BIND_VATTR, &a, sizeof a + 8);
    rp_pso_dirty = 0;
    uint64_t ver = rp_V.vbuf;
    test_formats = 0;
    rp_state_op(OP_BIND_VATTR, &a, sizeof a + 8);
    unsigned redundant = test_formats;
    CHECK(!rp_pso_dirty && rp_V.vbuf == ver);
    a.st[31] += 0x6d - 0x19;   // 同一格式的别名
    rp_state_op(OP_BIND_VATTR, &a, sizeof a + 8);
    CHECK(!rp_pso_dirty && rp_V.vbuf == ver && rp_S.attr[31].fmt == 0x19);
    a.st[31] += 0x78 - 0x6d;
    rp_state_op(OP_BIND_VATTR, &a, sizeof a + 8);
    CHECK(rp_pso_dirty && rp_V.vbuf != ver && rp_S.attr[31].fmt == 0x24 && rp_S.attr[31].offset == 31);
    struct rp_state predicted = rp_S;
    uint8_t chg = RP_CHG_DSS;
    ver = rp_V.vbuf; rp_pso_dirty = 0;
    a.n = 1;
    rp_state_apply(&predicted, &rp_R, OP_BIND_VATTR, &a, sizeof a + 8, &chg);
    CHECK(chg == (RP_CHG_PIPE | RP_CHG_DSS) && predicted.nattr == 1);
    for (a.n = -1; a.n <= 33; a.n += 34) rp_state_op(OP_BIND_VATTR, &a, sizeof a + 8);
    CHECK(!rp_pso_dirty && rp_V.vbuf == ver && rp_S.nattr == 32);
    // 第一组改变后，后续完整组和尾项都要落地；新旧数量相同时也要做格式转换。
    a.n = 11;
    rp_state_op(OP_BIND_VATTR, &a, sizeof a + 8);
    a.st[0] = 0x1d; a.st[5] = 0x78; a.st[10] = 0x70;
    rp_state_op(OP_BIND_VATTR, &a, sizeof a + 8);
    CHECK(rp_S.attr[0].fmt == 0x1d && rp_S.attr[5].fmt == 0x24 && rp_S.attr[10].fmt == 0x1c);
    // 从空表增长，覆盖 1~3 项尾部、完整组、等价格式和末项外的独立变化。
    for (int n = 0; n <= NVN_VATTR_MAX; n++) {
        a.n = n;
        for (int i = 0; i < n; i++) a.st[i] = 0x19;
        rp_state_op(OP_BIND_VATTR, &a, sizeof a + 8);
        CHECK(rp_S.nattr == n);
        for (int i = 0; i < n; i++) {
            ver = rp_V.vbuf; rp_pso_dirty = 0;
            a.st[i] = 0x6d;
            rp_state_op(OP_BIND_VATTR, &a, sizeof a + 8);
            CHECK(!rp_pso_dirty && rp_V.vbuf == ver && rp_S.attr[i].fmt == 0x19);
            a.st[i] |= 1u << 27;
            rp_state_op(OP_BIND_VATTR, &a, sizeof a + 8);
            CHECK(rp_pso_dirty && rp_V.vbuf != ver && rp_S.attr[i].stream == 1 && rp_S.attr[i].fmt == 0x19);
        }
    }

    g_buf_cpu_auto = 1;
    memset(g_pmem, 0x43, sizeof g_pmem);
    g_test_log_settled = 1; g_test_log_ser = 9; g_flag_buf_dirtylog = 1;
    nvn_be_pool_add(g_pmem, sizeof g_pmem);
    nvn_be_sub_begin();
    uint64_t addr[3] = {(uintptr_t)g_pmem + PG - 8, (uintptr_t)g_pmem + 2 * PG, (uintptr_t)g_pmem + 6 * PG};
    uint64_t len[3] = {16, PG, 32}, off[3];
    nvn_gpu_buf buf[3]; unsigned char ok[3];
    for (int i = 0; i < 3; i++) {
        test_page_sizes = 0;
        rp_buf_resolve_multi(3, addr, len, buf, off, ok);
        for (int j = 0; j < 3; j++) CHECK(ok[j] && off[j] == addr[j] - (uintptr_t)g_pmem);
    }
    unsigned reads = test_page_sizes;
    // 第一个范围跨页。新写只在末页，位置 2*PG 属于下一笔，不能多传一页。
    CHECK(buf[0] && buf[0]->cpu);
    if (buf[0] && buf[0]->cpu) {
        unsigned char *mirror = buf[0]->cpu;
        CHECK(mirror[PG - 1] == 0x43 && mirror[PG] == 0x43 && mirror[2 * PG] == 0x43);
        g_pmem[PG] = 0x68; g_pg_gen[1] = ++g_dirty_now;
        g_pmem[2 * PG] = 0x71; g_pg_gen[2] = ++g_dirty_now;
        g_test_log_ser++;
        // 已在同一提交中读过，后端桩只记录主段拷贝，不会替 GPU 执行它。
        g_nbw = 0;
        rp_buf_resolve_multi(1, addr, len, buf, off, ok);
        CHECK(ok[0] && g_nbw == 1 && g_bw[0].off == PG && g_bw[0].len == PG &&
              !g_bw[0].pre && g_bw[0].head[0] == 0x68);
        rp_buf_resolve_multi(1, addr + 1, len + 1, buf, off, ok);
        CHECK(ok[0] && g_nbw == 2 && g_bw[1].off == 2 * PG && g_bw[1].len == PG &&
              !g_bw[1].pre && g_bw[1].head[0] == 0x71);
    }
    nvn_be_sub_commit(); fake_complete(NVN_GPU_DONE_OK);
    nvn_be_pool_del(g_pmem);
    printf("repeat formats=%u (want 0), warm page-size reads=%u/3 (want 0)\n", redundant, reads);
    CHECK(redundant == 0);
    CHECK(reads == 0);
    printf("%s t_replay_ranges: %d checks, %d failures\n", g_fail ? "✗" : "✓", g_checks, g_fail);
}
#else
static uint64_t thread_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)) abort();
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
static void result(const char *name, int n, uint64_t start) {
    printf("%s %.5f\n", name, (double)(thread_ns() - start) / n);
}
enum { N = 400000 };
static void attr_case(const char *name, int n, int changed, int last) {
    p_bind_vattr a[2] = {0};
    a[0].n = a[1].n = n;
    for (int k = 0; k < n; k++) {
        a[0].st[k] = 0x19 + (k << 8);
        a[1].st[k] = a[0].st[k] + (last ? k >= n - changed : k < changed);
    }
    rp_state_op(OP_BIND_VATTR, &a[1], sizeof *a + 8);
    const uint64_t start = thread_ns();
    for (int i = 0; i < N; i++) rp_state_op(OP_BIND_VATTR, &a[i & 1], sizeof *a + 8);
    result(name, N, start);
}
static void measure(void) {
    rp_state_reset();
    attr_case("attr4-repeat", 4, 0, 0);
    attr_case("attr4-all", 4, 4, 0);
    attr_case("attr16-repeat", 16, 0, 0);
    attr_case("attr16-first", 16, 1, 0);
    attr_case("attr16-last", 16, 1, 1);
    attr_case("attr16-all", 16, 16, 0);
    attr_case("attr32-repeat", 32, 0, 0);
    attr_case("attr32-all", 32, 32, 0);
    g_test_log_settled = 1; g_test_log_ser = 9; g_flag_buf_dirtylog = 1;
    nvn_be_pool_add(g_pmem, sizeof g_pmem);
    nvn_be_sub_begin();
    uint64_t addr[8], len[8], off[8]; nvn_gpu_buf buf[8]; unsigned char ok[8];
    for (int j = 0; j < 8; j++) { addr[j] = (uintptr_t)g_pmem + (j % 4) * 2 * PG; len[j] = 64; }
    rp_buf_resolve_multi(8, addr, len, buf, off, ok);
    for (int multi = 1; multi <= 8; multi *= 8) {
        const uint64_t start = thread_ns();
        for (int i = 0; i < N / multi; i++) rp_buf_resolve_multi(multi, addr, len, buf, off, ok);
        result(multi == 1 ? "buf-one" : "buf-eight-per-range", N, start);
        for (int j = 0; j < multi; j++) if (!ok[j] || off[j] != addr[j] - (uintptr_t)g_pmem) abort();
    }
    uint64_t start = thread_ns();
    for (int i = 0; i < N; i++) {
        g_test_log_ser++;
        rp_buf_resolve_multi(1, addr, len, buf, off, ok);
    }
    result("buf-log-miss", N, start);
    nvn_be_sub_commit(); fake_complete(NVN_GPU_DONE_OK);
    nvn_be_pool_del(g_pmem);

    // 一次提交里每次都读新的非相邻页。计时段外建镜像、换提交，不能把重复命中混进来。
    enum { SPANS = BLOCK_TEST_PAGES / 2, SUBMITS = 1024 };
    g_block_mem = g_block_arena;
    nvn_be_pool_add(g_block_mem, BLOCK_TEST_PAGES * PG);
    uint64_t ranges[SPANS], bytes[SPANS], offsets[SPANS];
    nvn_gpu_buf buffers[SPANS]; unsigned char valid[SPANS];
    for (int j = 0; j < SPANS; j++) {
        ranges[j] = (uintptr_t)g_block_mem + j * 2 * PG;
        bytes[j] = 64;
    }
    uint64_t elapsed = 0;
    for (int i = 0; i <= SUBMITS; i++) {
        nvn_be_sub_begin();
        start = thread_ns();
        rp_buf_resolve_multi(SPANS, ranges, bytes, buffers, offsets, valid);
        const uint64_t delta = thread_ns() - start;
        if (i) elapsed += delta;
        for (int j = 0; j < SPANS; j++) if (!valid[j] || offsets[j] != (uint64_t)j * 2 * PG) abort();
        nvn_be_sub_commit(); fake_complete(NVN_GPU_DONE_OK);
    }
    printf("buf-disjoint %.5f\n", (double)elapsed / (SPANS * SUBMITS));
    nvn_be_pool_del(g_block_mem);
}
#endif
int main(void) {
#ifdef COUNT_WORK
    verify();
    return g_fail != 0;
#else
    measure();
    return 0;
#endif
}
