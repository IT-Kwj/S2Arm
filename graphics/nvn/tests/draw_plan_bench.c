// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 真实回放入口 + 宿主替身。每个进程只跑一种布局，建表和首笔在计时外。
#define main replay_main
#include "t_nvn_replay.c"
#undef main
#include <time.h>

// 输入只有原生 RGBA32F；两臂都有相同的设备能力查询。
uint32_t nvn_vk_vattr_scaled_ok_mask(void) { return 0; }
int nvn_vattr_must_cpu_decode(uint32_t fmt) { return fmt != NVN_FORMAT_RGBA32F; }

static uint64_t cpu_ns(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t)) abort();
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

int main(int argc, char **argv) {
    if (argc != 5) return 2;
    int entries = atoi(argv[1]), streams = atoi(argv[2]);
    if (entries < 0 || entries > RP_PROG_ENT_MAX || streams < 0 || streams > 16) return 2;
    const int alternate = atoi(argv[4]);
    pass_fresh(); res_fresh();
    rp_draw_same_force = atoi(argv[3]);
    nvn_be_pool_add(g_pmem, sizeof g_pmem);
    stream s = {0}; q_env(&s);
    p_bind_vattr *va = put(&s, OP_BIND_VATTR, sizeof *va); va->n = streams;
    p_bind_vstream *vs = put(&s, OP_BIND_VSTREAM, sizeof *vs); vs->n = 16;
    for (int i = 0; i < streams; i++) {
        const int j = (i * 7 + 1) % 16;
        va_st a = {.fmt = NVN_FORMAT_RGBA32F, .stream = j};
        memcpy(&va->st[i], &a, sizeof a);
        vs->st[j].stride = 16;
        p_bind_vbuf_single *vb = put(&s, OP_BIND_VBUF, sizeof *vb);
        vb->first = j; vb->size = 64; vb->addr = (uintptr_t)g_pmem + PG + j * 64 - 0x1000;
    }
    g_fprog.attr_mask = (1u << streams) - 1;
    tex_t tex = mk_tex(712, 0, NVN_FORMAT_RGBA8, 8, 8, 1, 0);
    samp_par sampler = {0};
    nvn_be_reg_tex(7, &tex, NULL); nvn_be_reg_samp(3, &sampler);
    nvn_be_set_tex_pool_n(8);
    for (int st = 0; st < 2; st++) {
        p_bind_handles *bh = put(&s, OP_BIND_TEX, sizeof *bh);
        bh->stage = st; bh->first = 5; bh->n = 1; bh->h[0] = 7 | 3 << 20;
        p_bind_buf *sb = put(&s, OP_BIND_SSBO, sizeof *sb);
        *sb = (p_bind_buf){.stage = st, .addr = (uintptr_t)g_pmem + PG * 2, .size = 64};
        p_bind_buf *ub = put(&s, OP_BIND_UBO, sizeof *ub);
        *ub = (p_bind_buf){.stage = st, .addr = (uintptr_t)g_pmem + PG * 3, .size = 64};
        g_fprog.nent[st] = entries;
        for (int i = 0; i < entries; i++) {
            nvn_gpu_layout_ent *e = &g_fprog.ent[st][i];
            e->count = 1; e->access = NVN_GPU_ACC_R;
            if (i % 4 == 0) { e->src_kind = NVN_RB_SBUFP; e->cls = NVN_GPU_RES_SSBO; }
            else if (i % 4 == 1) { e->src_kind = NVN_RB_CBUF; e->cls = NVN_GPU_RES_UBO; }
            else { e->src_kind = NVN_RB_TEX; e->src_reg = 5; e->cls = NVN_GPU_RES_TEX_SAMP; }
        }
    }
    rp_prog_read_mask_update(&g_fprog);
    q_draw(&s); end(&s); nvn_be_sub_begin(); nvn_be_exec(s.b);
    CHECK(g_gdraws == 1 && g_nvb == streams);
    if (entries) CHECK(g_nfb[0] == (unsigned)entries && g_nfb[1] == (unsigned)entries);
    p_draw dr = {.prim = 4, .count = 3, .instances = 1};
    p_bind_vbuf_single vb = {.first = 1, .size = 64};
    enum { N = 8192 };
    for (int batch = 0; batch < 4 && !g_fail; batch++) {
        const int before = g_gdraws, vb_before = g_nvb;
        const uint64_t start = cpu_ns();
        for (int i = 0; i < N; i++) {
            if (alternate) {
                vb.addr = (uintptr_t)g_pmem + PG + 64 + (i & 1) * 1024 - 0x1000;
                rp_state_op(OP_BIND_VBUF, &vb, sizeof vb + 8);
            }
            rp_draw(&g_fake_cmd, &dr, NULL, NULL);
        }
        const uint64_t elapsed = cpu_ns() - start;
        CHECK(g_gdraws - before == N && !g_draw_outside && !g_bind_outside);
        if (alternate) CHECK(g_nvb - vb_before >= N - 1);
        if (batch) printf("%.4f\n", (double)elapsed / N);
    }
    nvn_be_sub_commit(); fake_complete(NVN_GPU_DONE_OK);
    nvn_be_pool_del(g_pmem);
    return g_fail != 0;
}
