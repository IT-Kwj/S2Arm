// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 贴图副本按内存余量回收：两端共用的判据，只此一份。
//   iOS / Mac：nvn_mtl.m tex_idle_reclaim（#1386，11-18 起）；安卓 / 鸿蒙：回放层 rp_res.c rp_res_tex_evict。存储怎么放各端各写，这里只管「什么时候收、收谁、收多少」。
// 为什么要收：游戏贴图对象在 Switch 上只是游戏内存上的一个描述，不另占；宿主为它建的贴图副本随对象活着，开放世界里对象成千上万地活着，副本只涨不放
//   （iOS 0.5.8 一款开放世界 3D 游戏：帧 600 的 151 张 345 MB → 帧 80700 的 3419 张 3129 MB；安卓真机 12-16 长局：贴图显存 45 秒 0.54 → 3.25 GB 后被内核 OOM 杀）。
// 判据（12-16 起，方案 A「整池贴图按读回收」）：
//   什么时候：在账（端内可回收的贴图副本字节）超过预算才收；预算 = 物理内存 × NVN_RECLAIM_BUDGET_PERMILLE ‰（nvn_reclaim_budget），
//     不靠系统余量单独触发——同一份在账，余量随别的进程忽高忽低，余量不低时副本照样可以涨到被杀（安卓真机 12-16：余量 3.3–4.2 GB 维持 3 分钟后
//     一分钟内掉到 0.96 GB 被杀）。系统余量低于门槛（缺省 1536 MB）只当加速：要放的量取两者大的（nvn_reclaim_want）。
//   收谁：内容还在游戏内存里的（CPU 写的、没被 GPU 写过）、不是显示 / 视频解码目标、最近一次被读起闲置满 NVN_RECLAIM_IDLE_MS 毫秒的（按时间，不按提交次数：
//     提交密的时候按次数几秒就到），从最久没读的起（nvn_reclaim_sort）。组表（整池贴图数组）里的贴图按着色器记下的「已读」时刻算闲置，
//     放的时候不整张放，换成只留尾段 mip 的替身（nvn_reclaim_proxy_base：最长边 ≤ NVN_RECLAIM_PROXY_EDGE 的那一级起到末级，真内容）；
//     替身被读到 = 缺页，下一次提交换回整张、按游戏内存重传，缺页那几帧糊、不黑不花。按精确尺寸读的（texelFetch / 取尺寸）不换替身。
//   收多少：在账放到预算的 85%（nvn_reclaim_over），余量低时至少放到余量回 2 倍门槛。
//   放了之后：下次取用按游戏内存整张重建重传，内容一样。
#ifndef NVN_TEX_RECLAIM_H
#define NVN_TEX_RECLAIM_H
#include <stdint.h>
#include <stdlib.h>

enum {
    NVN_RECLAIM_IDLE = 300,    // 闲置满这么多次提交才算候选（iOS 起用的值；30 帧下约 10 秒）
    NVN_RECLAIM_EVERY = 30,    // 每这么多次提交看一次余量
    NVN_RECLAIM_LOW_MB = 1536, // 余量门槛缺省值（iOS DM_NVN_RECLAIM_MB / 安卓 nvk_tex_reclaim_mb 可改；0 = 不按余量加速）
    NVN_RECLAIM_IDLE_MS = 10000,          // 最近一次被读起闲置满这么多毫秒才算候选（按时间）
    NVN_RECLAIM_BUDGET_PERMILLE = 125,    // 预算 = 物理内存的千分之几（iOS DM_NVN_TEX_BUDGET_PERMILLE / 安卓 nvk_tex_budget_permille 可改；0 = 不设预算）
    NVN_RECLAIM_PROXY_EDGE = 64,          // 替身留的尾段 mip：从最长边不超过这么多纹素的那一级起
    NVN_RECLAIM_LOG_EVERY = 300,          // 常驻计数行每这么多次提交打一行
};

// 该放多少字节：余量 avail 不到门槛 low 时放到回 2 倍门槛；够了（或门槛 0）返回 0
static inline uint64_t nvn_reclaim_want(uint64_t avail, uint64_t low) {
    return low && avail < low ? 2 * low - avail : 0;
}
// 预算字节：物理内存 total × permille ‰（permille ≤ 0 = 不设预算，返回 0）
static inline uint64_t nvn_reclaim_budget(uint64_t total, int permille) {
    return permille > 0 ? total / 1000 * (uint64_t)permille : 0;
}
// 超预算该放多少字节：在账 held 超过预算时放到预算的 85%；没超（或预算 0）返回 0
static inline uint64_t nvn_reclaim_over(uint64_t held, uint64_t budget) {
    return budget && held > budget ? held - budget / 100 * 85 : 0;
}
// 按时间的闲置：now_ns / read_ns 同一个单调钟（纳秒），read_ns = 0 = 从没读过（按闲置算）
static inline int nvn_reclaim_idle_ns(uint64_t now_ns, uint64_t read_ns, uint64_t idle_ms) {
    return !read_ns || (now_ns > read_ns && now_ns - read_ns >= idle_ms * 1000000ull);
}
// 替身从第几级起：最长边（三维贴图连深度）≤ edge 的第一级；第 0 级就够小（放了不省）或级数不够（没有这一级）返回 0 = 不做替身
static inline uint32_t nvn_reclaim_proxy_base(uint32_t w, uint32_t h, uint32_t d3, uint32_t levels, uint32_t edge) {
    if (w <= edge && h <= edge && d3 <= edge) return 0;
    for (uint32_t k = 1; k < levels; k++) {
        uint32_t m = w >> k; if ((h >> k) > m) m = h >> k; if ((d3 >> k) > m) m = d3 >> k;
        if (m <= edge) return k;
    }
    return 0;
}
// 闲置够不够（按提交次数，旧判据；iOS 在换成按时间之前用）：now = 当前提交号，used = 最近一次取用时记的「提交号 + 1」（0 = 从没记过，按闲置算）
static inline int nvn_reclaim_idle(uint64_t now, uint64_t used, uint64_t idle) {
    return now + 1 - used >= idle;
}

typedef struct { uint64_t used, key, bytes; void *o; } nvn_reclaim_cand;   // key：端内认这张贴图的号（序号）；o：端内对象
static inline int nvn_reclaim_cmp_(const void *a, const void *b) {
    const nvn_reclaim_cand *x = a, *y = b;
    if (x->used != y->used) return x->used < y->used ? -1 : 1;
    return x->key < y->key ? -1 : x->key > y->key;   // 同一次提交里用过的按号排，结果与输入顺序无关
}
// 最久没用的排在前面
static inline void nvn_reclaim_sort(nvn_reclaim_cand *c, uint32_t n) {
    if (n > 1) qsort(c, n, sizeof *c, nvn_reclaim_cmp_);
}
#endif
