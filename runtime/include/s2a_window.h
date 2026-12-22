// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 安卓 / 鸿蒙地址窗口的最大值（唯一来源，不分平台可见）：平台实现先按它整块保留（android/native/runtime/platform/vawin_android.inc），
// 起局时 svc_mem 用 s2a_layout_need 算出本款跨度再 s2a_window_trim 收缩；布局预算（layout_android.inc）与宿主用例都引用它，
// 改窗口只改这一处。非安卓由 vawin.c 按本款跨度预留，不用这个值。
#pragma once
// Switch 2 应用池 9 GiB（svc_mem.c s2a_ounce_pool 的缺省值）：别名区上限不定的款要整块 63 GiB 别名区 + 完整普通堆，
//   普通堆最大就是这个池，窗口按它定大小。
#define S2A_SWITCH2_POOL 0x240000000ull
// 窗口先按最大值保留：63 GiB 别名区 + TLS/保护页 2 MiB + 栈区 2 GiB + 共享余量 96 MiB + Switch 2 池 9 GiB = 74 GiB + 98 MiB，
//   向上取整到 75 GiB（layout_android.inc 静态核这条算式）。原先 72 GiB 只剩约 6.9 GiB 给堆，Switch 2 款起局即报布局失败。
#define S2A_WIN_SIZE (75ull << 30)
// 有界 / 未测别名区的布局预算（与原窗口相同，这些款的布局不变），也是 75 GiB 保留不到时的退路：
//   退到它时只有「别名区上限不定 + 大堆」的款起不来，布局失败行写明窗口和需求的具体数字。
#define S2A_WIN_SIZE_MIN (72ull << 30)
