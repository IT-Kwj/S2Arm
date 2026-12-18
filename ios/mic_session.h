// 收音会话与音频会话类别（#2151 收音；D-XAF9 一款体育游戏声音断续）：iOS 收音要把会话类别切到 PlayAndRecord，用完切回三选一（ios/app.m audio_category_set）。
//   每切一次类别系统都要重配音频路由，正在放的声音断一下。一款体育游戏一局里每秒开 / 关一次收音流，原先开就切、关就切回：一局切了 170 次，声音断断续续；
//   玩家还拒了麦克风权限，切成 PlayAndRecord 本来也收不了音。本头只放纯 C 的判定（单测 runtime/tests/t_mic_session.c），会话调用在 ios/app.m：
//   ① 权限被拒：不切 PlayAndRecord（收不了音，切了只会断声）；
//   ② 有收音会话开着：PlayAndRecord（还没问过的也切：玩家一允许就要能起队列）；
//   ③ 最后一个会话关掉后再保持 S2A_MIC_HOLD_MS：这期间再开就不用切，到点没人再开才切回（app.m 关时不当场切，按保持时长延后重判）
#pragma once
#include <stdint.h>

#define S2A_MIC_HOLD_MS 3000
enum { S2A_MIC_GRANTED = 0, S2A_MIC_DENIED = 1, S2A_MIC_UNDETERMINED = 2 };   // 同 s2a_mic_state 的取值

// 该不该处在 PlayAndRecord。users = 正开着的收音会话数；perm = 当前录音权限；now_ms / last_end_ms = 单调钟毫秒，last_end_ms < 0 = 还没关过会话
static inline int s2a_mic_want_record(int users, int perm, int64_t now_ms, int64_t last_end_ms) {
    if (perm == S2A_MIC_DENIED) return 0;
    if (users > 0) return 1;
    return last_end_ms >= 0 && now_ms - last_end_ms < S2A_MIC_HOLD_MS;
}
