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
#include <stdio.h>

enum {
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
// 闲了多久（纳秒）：now_ns / read_ns 同一个单调钟。read_ns = 0 = 从没读过 → UINT64_MAX；read_ns ≥ now_ns（扫描开始后才用到的，
//   或刚用过）→ 0，不做无符号减法回绕。判定（nvn_reclaim_idle_ns）与审计行都只经这里取，不各写各的减法
//   （12-17 iOS 冷局：审计行拿提交计数减纳秒时刻，打出「idle 18445155828681535262 submissions」）
static inline uint64_t nvn_reclaim_idle_age_ns(uint64_t now_ns, uint64_t read_ns) {
    return !read_ns ? UINT64_MAX : now_ns > read_ns ? now_ns - read_ns : 0;
}
// 按时间的闲置：闲了 > 0 且不少于 idle_ms；从没读过按闲置算
static inline int nvn_reclaim_idle_ns(uint64_t now_ns, uint64_t read_ns, uint64_t idle_ms) {
    const uint64_t age = nvn_reclaim_idle_age_ns(now_ns, read_ns);
    return age && age >= idle_ms * 1000000ull;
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
// 常驻计数（两端同一份口径、同一行格式；本窗 = 上一行之后）。端内只管往里记数，打行用 nvn_reclaim_line
typedef struct {
    uint64_t budget, held, avail, total, proxies, next_log;   // proxies：替身在用张数（端内现数）
    uint64_t win_full, win_proxy, win_bytes, win_miss, win_back, miss_all, no_proxy, exact, pinned, unmarked;
    int miss_ids[8]; uint32_t nmiss_ids;   // 本窗缺页的格号（前 8 个）
    uint64_t other_n, other_bytes, other_top_bytes; const char *other_top;   // 在账里不归回收管的（端内按原因分）：张数、字节、字节最多的原因
    // 本窗回收自身的开销（端内按需记；win_looks 为 0 的端行里不出这一段）：看了几次、其中几次全扫，耗时与持锁时长（纳秒）的合计与单次最长
    uint64_t win_looks, win_scans, win_ns, win_max_ns, win_lock_ns, win_lock_max_ns;
} nvn_reclaim_stat;
// 记一次回收自身的开销：ns 这次总耗时、lock_ns 这次持锁合计、scanned 这次全扫了没有
static inline void nvn_reclaim_cost(nvn_reclaim_stat *s, uint64_t ns, uint64_t lock_ns, int scanned) {
    s->win_looks++; s->win_scans += scanned != 0; s->win_ns += ns; s->win_lock_ns += lock_ns;
    if (ns > s->win_max_ns) s->win_max_ns = ns;
    if (lock_ns > s->win_lock_max_ns) s->win_lock_max_ns = lock_ns;
}
// 不归回收管的贴图按原因累加（调用方每轮先清零 n / bytes 两个数组）；写进 s：合计与字节最多的那条
static inline void nvn_reclaim_other(nvn_reclaim_stat *s, const char *const *why, const uint64_t *n, const uint64_t *bytes, int nwhy) {
    s->other_n = s->other_bytes = s->other_top_bytes = 0; s->other_top = NULL;
    for (int i = 0; i < nwhy; i++) { s->other_n += n[i]; s->other_bytes += bytes[i]; if (bytes[i] > s->other_top_bytes) { s->other_top_bytes = bytes[i]; s->other_top = why[i]; } }
}
// 记一次缺页（格号 id）
static inline void nvn_reclaim_miss(nvn_reclaim_stat *s, int id) {
    s->win_miss++; s->miss_all++;
    if (s->nmiss_ids < sizeof s->miss_ids / sizeof s->miss_ids[0]) s->miss_ids[s->nmiss_ids++] = id;
}
// 这次提交该不该打行（每 NVN_RECLAIM_LOG_EVERY 次提交一行；第一次调只定下一行在哪）
static inline int nvn_reclaim_log_due(nvn_reclaim_stat *s, uint64_t sub) {
    if (!s->next_log) { s->next_log = sub + NVN_RECLAIM_LOG_EVERY; return 0; }
    if (sub < s->next_log) return 0;
    s->next_log = sub + NVN_RECLAIM_LOG_EVERY; return 1;
}
// 常驻计数行；打完清本窗计数
static inline void nvn_reclaim_line(char *line, size_t cap, nvn_reclaim_stat *s, uint64_t sub, int permille) {
    char ids[96]; size_t o = 0; ids[0] = 0;
    for (uint32_t i = 0; i < s->nmiss_ids && o < sizeof ids - 12; i++) o += (size_t)snprintf(ids + o, sizeof ids - o, "%s%d", i ? "," : "", s->miss_ids[i]);
    const int r = snprintf(line, cap, "[贴图回收] 提交 %llu：预算 %.0f MiB（物理 %.0f MiB × %d‰）/ 在账 %.0f MiB / 余量 %.0f MiB；本窗放 %llu 张（整张 %llu、换替身 %llu）%.1f MiB；"
             "缺页 本窗 %llu 次（格号 %s）累计 %llu 次，换回 %llu 张；替身在用 %llu 张；不换替身：要原尺寸 %llu、无尾段 %llu；钉住 %llu（其中离线库程序读整池 %llu）；"
             "在账里不归回收管 %llu 张 %.0f MiB（最多：%s %.0f MiB）",
             (unsigned long long)sub, (double)s->budget / 1048576.0, (double)s->total / 1048576.0, permille,
             (double)s->held / 1048576.0, (double)s->avail / 1048576.0, (unsigned long long)(s->win_full + s->win_proxy), (unsigned long long)s->win_full,
             (unsigned long long)s->win_proxy, (double)s->win_bytes / 1048576.0, (unsigned long long)s->win_miss, s->nmiss_ids ? ids : "无",
             (unsigned long long)s->miss_all, (unsigned long long)s->win_back, (unsigned long long)s->proxies, (unsigned long long)s->exact,
             (unsigned long long)s->no_proxy, (unsigned long long)s->pinned, (unsigned long long)s->unmarked,
             (unsigned long long)s->other_n, (double)s->other_bytes / 1048576.0, s->other_top ? s->other_top : "无", (double)s->other_top_bytes / 1048576.0);
    if (r < 0 && cap) line[0] = 0;   // 用返回值：行比 cap 长就截断（只是日志），gcc 的截断告警只对丢弃返回值的调用报
    const size_t used = r < 0 ? 0 : (size_t)r < cap ? (size_t)r : cap ? cap - 1 : 0;
    if (s->win_looks && used + 1 < cap) {
        const int r2 = snprintf(line + used, cap - used, "；回收本身 本窗看 %llu 次（全扫 %llu）耗时共 %.2f ms 单次最长 %.2f ms，持锁共 %.2f ms 单次最长 %.2f ms",
                                (unsigned long long)s->win_looks, (unsigned long long)s->win_scans, (double)s->win_ns / 1e6, (double)s->win_max_ns / 1e6,
                                (double)s->win_lock_ns / 1e6, (double)s->win_lock_max_ns / 1e6);
        if (r2 < 0) line[used] = 0;
    }
    s->win_full = s->win_proxy = s->win_bytes = s->win_miss = s->win_back = 0; s->nmiss_ids = 0;
    s->win_looks = s->win_scans = s->win_ns = s->win_max_ns = s->win_lock_ns = s->win_lock_max_ns = 0;
}
#endif
