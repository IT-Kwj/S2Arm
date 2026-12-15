// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 并行回放切 chunk 规划器宿主单测（rp_split.c 纯逻辑直链，无替身）。
// 红行带名字标记（mutation 负对照按标记判红在哪一项）：
//   RED T1-shape / T3-minpass / T4-max / T6-cover / T7-classify / T9-kcalc / T10-nobounds / T12-min-tail。
#include <stdio.h>
#include <string.h>
#include "rp_split.h"
#include "nvn_obj.h"
#include "nvn2_cmd.h"

static int g_checks, g_fail;
static void check(int ok, const char *red, const char *what) {
    g_checks++;
    if (ok) return;
    g_fail++;
    printf("RED %s：%s\n", red, what);
    fflush(stdout);
}

// 构造边界表：cum[i] = 第 i 个顶层关通道的累计通道数，ptr = (i+1)*8。
static unsigned mk_bounds(rp_split_bound *b, const unsigned *cum, unsigned nb) {
    for (unsigned i = 0; i < nb; i++) { b[i].ptr = (uint64_t)(i + 1) * 8u; b[i].pass_cum = cum[i]; }
    return nb;
}
static unsigned seq_bounds(rp_split_bound *b, unsigned total) {   // cum = 1..total
    for (unsigned i = 0; i < total; i++) { b[i].ptr = (uint64_t)(i + 1) * 8u; b[i].pass_cum = i + 1; }
    return total;
}

int main(void) {
    static rp_split_bound b[RP_SPLIT_MAX_BOUNDS];
    rp_split_plan pl;

    // T1：41 通道、min 8、上限 4 → 4 块 [10,10,10,11]，切线 ptr 80/160/240
    {
        unsigned nb = seq_bounds(b, 41);
        unsigned k = rp_split_plan_bounds(b, nb, 41, 8, 4, &pl);
        check(k == 4 && pl.n == 4 && pl.passes[0] == 10 && pl.passes[1] == 10 && pl.passes[2] == 10 && pl.passes[3] == 11
                  && pl.start_ptr[1] == 80 && pl.start_ptr[2] == 160 && pl.start_ptr[3] == 240,
              "T1-shape", "41 通道应均分成 [10,10,10,11]、切线 ptr 80/160/240");
    }
    // T3：通道数不够两块下限 → 不拆
    {
        unsigned nb = seq_bounds(b, 15);
        check(rp_split_plan_bounds(b, nb, 15, 8, 4, &pl) == 1, "T3-minpass", "通道数 < 2*下限必须不拆");
    }
    // T4：上限 2 → 最多 2 块
    {
        unsigned nb = seq_bounds(b, 41);
        check(rp_split_plan_bounds(b, nb, 41, 4, 2, &pl) == 2, "T4-max", "max_chunks=2 时只拆 2 块");
    }
    // T6：覆盖分区：ptr 严格递增、各块通道合计 = 总数
    {
        unsigned nb = seq_bounds(b, 41);
        unsigned k = rp_split_plan_bounds(b, nb, 41, 8, 4, &pl);
        unsigned sum = 0;
        int mono = 1;
        for (unsigned i = 0; i < k; i++) { sum += pl.passes[i]; if (i && pl.start_ptr[i] <= pl.start_ptr[i - 1]) mono = 0; }
        check(sum == 41 && mono && pl.start_ptr[0] == 0, "T6-cover", "chunk 起点递增、通道合计 = 总数、首块起点 0");
    }
    // T7：分类表
    {
        unsigned char pc, hz, df;
#define CL(op) rp_split_classify(op, &pc, &hz, &df)
        CL(OP_SET_RT);        check(pc == 1 && hz == 0 && df == 0, "T7-classify", "SET_RT=关通道");
        CL(OP_END);           check(pc == 1 && hz == 0 && df == 0, "T7-classify", "END=关通道");
        CL(OP_BARRIER);       check(pc == 1 && hz == 0 && df == 0, "T7-classify", "BARRIER=关通道");
        CL(OP_CLEAR_COLOR);   check(pc == 1 && hz == 0 && df == 0, "T7-classify", "CLEAR_COLOR=关通道候选");
        CL(OP_DLSS);          check(pc == 1 && hz == 0 && df == 0, "T7-classify", "DLSS=通道外求值（关通道候选）");
        CL(OP_REPORT_COUNTER); check(pc == 1 && hz == 0 && df == 1, "T7-classify", "REPORT_COUNTER=关通道+延迟（录制侧仍做）");
        CL(OP_FENCE_SYNC);    check(pc == 0 && hz == 0 && df == 1, "T7-classify", "FENCE_SYNC=延迟");
        CL(OP_SIGNAL_EVENT);  check(pc == 0 && hz == 0 && df == 1, "T7-classify", "SIGNAL_EVENT=延迟");
        CL(OP_WAIT_SYNC);     check(pc == 0 && hz == 0 && df == 1, "T7-classify", "WAIT_SYNC=延迟（只校验）");
        CL(OP_RENDER_COND);   check(pc == 0 && hz == 0 && df == 1, "T7-classify", "RENDER_COND=延迟");
        CL(OP_COPY_T2B);      check(pc == 0 && hz == 1 && df == 0, "T7-classify", "COPY_T2B=hazard");
        CL(OP_RESET_COUNTER); check(pc == 0 && hz == 1 && df == 0, "T7-classify", "RESET_COUNTER=hazard");
        CL(OP_CALL);          check(pc == 0 && hz == 0 && df == 0, "T7-classify", "CALL=递归扁平化");
        CL(OP_JUMP);          check(pc == 0 && hz == 0 && df == 0, "T7-classify", "JUMP=沿链走");
        CL(OP_DISPATCH);      check(pc == 0 && hz == 0 && df == 0, "T7-classify", "DISPATCH=GPU 写");
        CL(OP_CLEAR_TEX);     check(pc == 0 && hz == 0 && df == 0, "T7-classify", "CLEAR_TEX=传输类");
        CL(OP_DRAW);          check(pc == 0 && hz == 0 && df == 0, "T7-classify", "DRAW=普通");
#undef CL
    }
    // T9：K 由下限算（20 通道 min 8 → 2 块 [10,10]）
    {
        unsigned nb = seq_bounds(b, 20);
        unsigned k = rp_split_plan_bounds(b, nb, 20, 8, 4, &pl);
        check(k == 2 && pl.passes[0] == 10 && pl.passes[1] == 10, "T9-kcalc", "K 应按下限算成 2 块");
    }
    // T10：没有边界 → 不拆
    {
        check(rp_split_plan_bounds(b, 0, 41, 8, 4, &pl) == 1 && pl.capped == 0, "T10-nobounds", "空边界表必须不拆");
    }
    // T12：切线要给后面每块留足下限（cum {8,18,19,20}、total 25、min 8、K3 → 第二切线无合规点 → 2 块）
    {
        const unsigned cum[4] = {8, 18, 19, 20};
        unsigned nb = mk_bounds(b, cum, 4);
        unsigned k = rp_split_plan_bounds(b, nb, 25, 8, 3, &pl);
        check(k == 2 && pl.passes[0] == 8 && pl.passes[1] == 17, "T12-min-tail", "留不足下限的切线必须弃");
    }
    printf("t_rp_split：%d 项检查，%d 项红\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
