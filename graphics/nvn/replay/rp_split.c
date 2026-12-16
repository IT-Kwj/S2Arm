// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 并行回放切 chunk 规划器：见 rp_split.h。纯逻辑、无平台依赖，宿主单测 t_rp_split.c 直链。
#include "rp_split.h"
#include "nvn_obj.h"
#include "nvn2_cmd.h"

void rp_split_classify(unsigned op, unsigned char *pass_close, unsigned char *hazard, unsigned char *defer) {
    unsigned char pc = 0, hz = 0, df = 0;
    switch (op) {
    // 通道关闭候选点（与 rp_pass.c 的通道结束原因对照：换目标 / 中途整屏清除 / 屏障 / 收尾）。
    // 中途清除若并没真关通道，这里只是多给一个切点：通道开闭状态随 chunk 起点快照带走，语义不变。
    // 计数器报告在 walk 时会 rp_pass_flush 关通道，同记。
    case OP_SET_RT: case OP_CLEAR_COLOR: case OP_CLEAR_DS: case OP_BARRIER: case OP_END: case OP_DLSS:
        pc = 1;
        break;
    // CPU 侧顺序语义无法推迟/分份：回读（CPU 读 GPU 结果）、遮挡复位（查询状态机与段声明纠缠）。
    case OP_COPY_T2B: case OP_RESET_COUNTER:
        hz = 1;
        break;
    // 前缀走在主线程按流序完成 CPU 侧；并行录制者 skip_defer 跳过。
    // 段栅栏发布推迟到前缀走（值 = g_fence+SUB_STEP，提交内常量）；事件回写登记 / 同步校验 / 条件渲染判定同理。
    case OP_FENCE_SYNC: case OP_SIGNAL_EVENT: case OP_WAIT_SYNC: case OP_RENDER_COND:
        df = 1;
        break;
    // 计数器报告：条件渲染注记归前缀走（defer），时间戳查询命令与回写表项归录制者按流序做；walk 时关通道。
    case OP_REPORT_COUNTER:
        pc = 1;
        df = 1;
        break;
    // OP_CALL 递归扁平化、OP_JUMP 沿链走：都不是 hazard（见头文件）。
    default:
        break;
    }
    *pass_close = pc;
    *hazard = hz;
    *defer = df;
}

unsigned rp_split_plan_bounds(const rp_split_bound *b, unsigned nb, unsigned total_passes, unsigned min_passes, unsigned max_chunks, rp_split_plan *out) {
    if (!out) return 0;                       // 判空在最前：下面先解引用 out
    memset(out, 0, sizeof *out);               // 整体清零：start_ptr / capped / hazard_seen 不给调用方留未初始化的栈值（clang 下单测会红）
    out->n = 1;
    out->passes[0] = total_passes;
    out->total_passes = total_passes;
    if (!b || nb == 0) return 1;
    if (max_chunks > RP_SPLIT_MAX_CHUNKS) max_chunks = RP_SPLIT_MAX_CHUNKS;
    if (min_passes == 0 || max_chunks < 2 || total_passes < 2 * min_passes) return 1;
    unsigned K = total_passes / min_passes;
    if (K > max_chunks) K = max_chunks;
    const unsigned target = total_passes / K;
    unsigned cutcum[RP_SPLIT_MAX_CHUNKS];
    unsigned c = 0, bi = 0;
    for (unsigned j = 1; j < K; j++) {
        const unsigned want = j * target;                           // 第 j 条切线的目标累计通道
        const unsigned cap = total_passes - (K - j) * min_passes;   // 给后面每块留足下限的上限
        while (bi < nb && (b[bi].pass_cum < want || b[bi].pass_cum > cap)) bi++;
        if (bi >= nb) break;                                        // 留不出合规切点：少拆一块
        if (c && out->start_ptr[c] == b[bi].ptr) { bi++; continue; }   // 同址去重
        cutcum[c] = b[bi].pass_cum;
        out->start_ptr[c + 1] = b[bi].ptr;
        c++;
        bi++;
    }
    unsigned prev = 0;
    for (unsigned j = 0; j < c; j++) { out->passes[j] = cutcum[j] - prev; prev = cutcum[j]; }
    out->passes[c] = total_passes - prev;
    out->n = c + 1;
    return out->n;
}
