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

// GPU 提频只看被后端接受的主呈现。瞬时掉档保留原目标，连续换档才重新定标。
// 帧数、目标和请求档变化次数一起取，避免把两个目标的窗口拼在一起。ADPF 独立计算。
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
