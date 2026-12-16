// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 成批新配方之后尽快落盘（nvn_warm.c 协调线程，开关 nvk_warm_burst_save，缺省 1）。纯逻辑，宿主单测 android/tests/nvn_warm_burst_test.c。
// 为什么：清单只在 30 秒定期落盘与停局时写。bench / 玩家直接杀进程没有停局，最后一次定期落盘之后记下的配方全丢——
//   进新区域那一批首遇管线正好在一个「最后 30 秒」里时，下一局清单里没有它们，预热不会提前建，进同一区域照样现建、照样卡
//   （12-03 f2c-far-pr273：没有「停局落盘」行，靠的是最后一次定期落盘碰巧落在那一批之后）。
// 判据：自上次落盘以来新收的管线配方 ≥ min_new，且这批已经安静了 quiet_ms（这段时间没再收新配方：提交线程这时不在往清单里插，
//   落盘持清单锁的那几毫秒不撞成批首遇），且离上次落盘 ≥ min_gap_ms（不因为零星新配方频繁写盘）。
//   周期落盘照旧；两者都把 saved 推到当时的条数。
#pragma once
#include <stdint.h>

struct warm_burst {
    uint64_t seen;        // 上一次看到的「本局新收配方」累计数
    uint64_t saved;       // 上一次落盘时的累计数
    int64_t changed_ms;   // seen 上一次变化的时刻
};

// 每轮调一次：recs = 本局新收管线配方的累计数（nvk_pipe_warm_stats.recorded），now / last_save 同一单调钟毫秒。返回 1 = 该落盘了（调用方落盘后调 warm_burst_saved）。
static inline int warm_burst_due(struct warm_burst *b, uint64_t recs, int64_t now, int64_t last_save, int64_t quiet_ms, int64_t min_gap_ms, uint64_t min_new) {
    if (recs != b->seen) { b->seen = recs; b->changed_ms = now; }
#ifdef NVN_WARM_NEG_NO_BURST
    (void)last_save; (void)quiet_ms; (void)min_gap_ms; (void)min_new; return 0;   // 负对照（宿主单测）：只靠 30 秒周期
#else
    return recs >= b->saved + min_new && now - b->changed_ms >= quiet_ms && now - last_save >= min_gap_ms;
#endif
}
static inline void warm_burst_saved(struct warm_burst *b, uint64_t recs) { b->saved = recs; }

// 后台规范预热给绘制路径让路（backend_vulkan.c nvn_gpu_vk_gfx_warm_pipeline 每建一条之前问一次，忙就隔 10 毫秒再问）。
//   玩家路上的建永远比后台的优先：规范预热单条要编 1–7 秒，12-16 长局绘制路径成批首遇时它照编不误，
//   提交线程 32 笔接手建管线用了 33.9 秒、53 秒里 3.7 帧/秒。
// 忙 = 绘制路径正有管线在驱动里建（creating > 0），或上一条绘制路径建完还不到 tail_ns：成批首遇是一串，
//   两条之间的空当不放预热插进去开一条要编几秒的。时刻同一单调钟纳秒；last_end = 0 表示本局还没有过。
static inline int warm_draw_busy(unsigned creating, uint64_t now, uint64_t last_end, uint64_t tail_ns) {
#ifdef NVN_WARM_NEG_NO_YIELD
    (void)creating; (void)now; (void)last_end; (void)tail_ns; return 0;   // 负对照（宿主单测）：不让路
#else
    return creating > 0 || (last_end && now - last_end < tail_ns);
#endif
}
