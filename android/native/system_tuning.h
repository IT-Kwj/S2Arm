/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 S2Arm contributors */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// A4（#48）：系统游戏模式 = 省电档时直连 present 周期取 max(原周期, 33.3 ms)。
// Java 轮询 GameManager.getGameMode() 后经 NativeBridge.setBatteryCap 写；直连 present_period 每帧读。
void s2a_android_set_battery_limit(int enabled);
int s2a_android_battery_limit(void);
uint64_t s2a_android_limit_frame_period(uint64_t period_ns);

// A3（#48）：直连 present_period 每次求值登记最终周期（含取图），Java 轮询后经 Surface.setFrameRate 投显示刷新率。
// 0 = 还没登记 / 无上限路径。
void s2a_android_present_note(uint64_t period_ns);
uint64_t s2a_android_present_ns(void);

// 本局最短周期：只按被后端接受的主呈现登记，本局登记过的最短周期，不短于 60 帧（16,666,667 ns），再按省电档取上限；只降不升。
// 动态间隔的游戏掉到 30 / 20 帧后「实际帧率 = 当前周期」，按当前周期判永远不慢；托底判定对本局最短周期比，时钟才留在游戏能升回去的位置。
// 0 = 本局还没登记，或当前请求的是 0（无上限路径）。帧数、目标和请求档变化次数一起取，避免把两个请求档的窗口拼在一起。开局 / 停局清零。
#define S2A_ANDROID_PERIOD_FLOOR_NS 16666667ull
struct s2a_present_progress {
    uint64_t frames, period_ns, changes;
};
void s2a_android_session_period_reset(void);
void s2a_android_session_period_pause(void);
uint64_t s2a_android_session_frame(uint64_t period_ns, uint64_t now_ns);  // 返回相邻呈现间隔，首帧为 0
struct s2a_present_progress s2a_android_session_progress(void);
static inline uint64_t s2a_android_session_period_ns(void) { return s2a_android_session_progress().period_ns; }

#ifdef __cplusplus
}
#endif
