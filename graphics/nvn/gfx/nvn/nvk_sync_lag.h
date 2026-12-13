// SPDX-License-Identifier: Apache-2.0
// 开关 nvk_sync_lag（跨帧重叠档，回放层 rp_exec.c nvn_be_wait 的语义：0 旧行为真等 / 1 一次提交在飞 / 2 诊断一律不等 /
//   3 每帧一次额度 / 4 数据相关 / 6 有界跨帧重叠）的缺省值只在这里一处，回放层读它的地方一律经 nvk_sync_lag()。
//   后端 nvk_mem_cached 的缺省仍按显式 nvk_sync_lag 属性读（未设属性时回退 0）；平台缺省 6 不会把它打开，
//   默认态保持 mc=0（三芯 mc=0 与 mc=1 FPS 一致，省约 180 MB）。
//   S2Harmony 的宿主单测 android/tests/nvk_sync_lag_source_test.sh 核「只此一处读这个开关」；S2Arm 没有这个测试。
#ifndef NVK_SYNC_LAG_H
#define NVK_SYNC_LAG_H
#include "nvn_plat.h"
// 缺省分端：鸿蒙 / 安卓 6（有界跨帧重叠，ADR-015；Adreno 830 / Mali-G925 / Mali-G710 三芯真机已验），其他平台保持回放层原缺省 1。
// 安卓可用 debug.s2a.nvk_sync_lag=1 回退到原行为。S2A_TEST_ANDROID_SPLIT 让宿主单测按安卓缺省编译。
#if defined(__OHOS__) || defined(__ANDROID__) || defined(S2A_TEST_ANDROID_SPLIT)
#define NVK_SYNC_LAG_DEFAULT 6
#else
#define NVK_SYNC_LAG_DEFAULT 1
#endif
// 回写读时等（开关 nvk_lwb_readwait = 目标长度上限字节）的缺省也在这里一处：安卓开、上限 128 字节
//   （= 鸿蒙实测修湖面白块用的那一档）；苹果 / 鸿蒙保持 0 关。S2A_TEST_ANDROID_SPLIT 让宿主单测按安卓缺省编译。
#if defined(__ANDROID__) || defined(S2A_TEST_ANDROID_SPLIT)
#  define NVK_LWB_READWAIT_DEFAULT 128
#else
#  define NVK_LWB_READWAIT_DEFAULT 0
#endif
static inline int nvk_sync_lag(void) {
    static int v = -1;
    if (v < 0) v = nvn_plat_flag("nvk_sync_lag", NVK_SYNC_LAG_DEFAULT);
    return v;
}
#endif
