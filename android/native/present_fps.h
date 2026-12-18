// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
//
// 上屏帧率行：安卓所有呈现路径（NVN、通用 GPU、Vulkan 直连）每成功上屏一帧调一次 s2a_present_fps_note，
// 同一个函数、同一个 5 秒窗口、同一种格式写进宿主日志与 logcat。自检、作废判据、读数只认这一种行（S2A_PRESENT_FPS_ERE）。
// 原先三条路径各打各的（「实际 x 帧/秒」「呈现 x 帧/s」，Vulkan 直连不打），判据只认一种，换了路径就当没出画面。
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { S2A_PRESENT_NVN = 1, S2A_PRESENT_GENERIC = 2, S2A_PRESENT_DIRECT_VK = 3 };

#define S2A_PRESENT_FPS_WINDOW_NS 5000000000ull
// 行格式：上屏帧率：<窗口秒> 秒 <帧数> 帧、<帧率> 帧/秒（<路径>）——帧数 = 窗口里相邻两次上屏的间隔数，帧率 = 帧数 ÷ 窗口秒
#define S2A_PRESENT_FPS_ERE "上屏帧率：([0-9]+\\.[0-9]) 秒 ([0-9]+) 帧、([0-9]+\\.[0-9]) 帧/秒（([^）]+)）"

void s2a_present_fps_note(int path);   // 每次成功上屏（已入队）一次；任意线程
void s2a_present_fps_reset(void);      // 前后台 / 显示面变化：丢掉没满的窗口（那一段不是游戏在出图），下一帧重新起窗
// 纯格式化（单测与日志同用）：返回写入长度
int s2a_present_fps_format(char *out, size_t n, uint64_t span_ns, uint64_t frames, int path);

#ifdef __cplusplus
}
#endif
