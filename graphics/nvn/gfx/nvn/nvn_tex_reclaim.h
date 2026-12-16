// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 贴图副本按内存余量回收：两端共用的判据，只此一份。
//   iOS / Mac：nvn_mtl.m tex_idle_reclaim（#1386，11-18 起）；安卓 / 鸿蒙：回放层 rp_res.c rp_res_tex_evict。存储怎么放各端各写，这里只管「什么时候收、收谁、收多少」。
// 为什么要收：游戏贴图对象在 Switch 上只是游戏内存上的一个描述，不另占；宿主为它建的贴图副本随对象活着，开放世界里对象成千上万地活着，副本只涨不放
//   （iOS 0.5.8 一款开放世界 3D 游戏：帧 600 的 151 张 345 MB → 帧 80700 的 3419 张 3129 MB；安卓真机 12-16 长局：贴图显存 45 秒 0.54 → 3.25 GB 后被内核 OOM 杀）。
// 判据：
//   什么时候：每 NVN_RECLAIM_EVERY 次提交看一次余量（iOS os_proc_available_memory；安卓 MemAvailable），余量 < 门槛（缺省 1536 MB）才收。
//   收谁：内容还在游戏内存里的（CPU 写的、没被 GPU 写过）、没被组表钉住的（GPU 可能随时动态索引）、不是显示 / 视频解码目标、闲置满 NVN_RECLAIM_IDLE 次提交的，
//     从最久没用的起（nvn_reclaim_sort）。端内另有不可收的状态（共用表、按需落回、内部分辨率换底等）由各端在候选前挡掉。
//   收多少：放到余量回到 2 倍门槛为止（nvn_reclaim_want）；按各端报的存储字节累加。
//   放了之后：下次取用按游戏内存整张重建重传，内容一样。
#ifndef NVN_TEX_RECLAIM_H
#define NVN_TEX_RECLAIM_H
#include <stdint.h>
#include <stdlib.h>

enum {
    NVN_RECLAIM_IDLE = 300,    // 闲置满这么多次提交才算候选（iOS 起用的值；30 帧下约 10 秒）
    NVN_RECLAIM_EVERY = 30,    // 每这么多次提交看一次余量
    NVN_RECLAIM_LOW_MB = 1536, // 余量门槛缺省值（iOS DM_NVN_RECLAIM_MB / 安卓 nvk_tex_reclaim_mb 可改；0 = 不收）
};

// 该放多少字节：余量 avail 不到门槛 low 时放到回 2 倍门槛；够了（或门槛 0）返回 0
static inline uint64_t nvn_reclaim_want(uint64_t avail, uint64_t low) {
    return low && avail < low ? 2 * low - avail : 0;
}
// 闲置够不够：now = 当前提交号，used = 最近一次取用时记的「提交号 + 1」（0 = 从没记过，按闲置算）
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
