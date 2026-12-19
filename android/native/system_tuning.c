/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 S2Arm contributors */
#include "system_tuning.h"
#include <stdatomic.h>
#include <pthread.h>

static _Atomic int battery_limit;
static _Atomic uint64_t present_ns;

void s2a_android_set_battery_limit(int enabled) { atomic_store(&battery_limit, !!enabled); }
int s2a_android_battery_limit(void) { return atomic_load(&battery_limit); }
uint64_t s2a_android_limit_frame_period(uint64_t period_ns) {
    const uint64_t min_ns = 33333334ull;  // ceil(1 second / 30), applied to the final period
    return s2a_android_battery_limit() && period_ns < min_ns ? min_ns : period_ns;
}

void s2a_android_present_note(uint64_t period_ns) { atomic_store(&present_ns, period_ns); }
uint64_t s2a_android_present_ns(void) { return atomic_load(&present_ns); }

// 本局最短周期（参照 BananaNative vka_dev.c vka_floor_period_ns）：只按被后端接受的主呈现登记（取图在游戏第一次指定交换间隔之前
//   也会求 present_period，它不能证明出过一帧），登记值只降不升，开局 / 停局清零。
//   不自动升回较慢的周期：动态间隔的游戏掉到 30 / 20 帧后「实际帧率 = 当前周期」，按当前周期判永远不慢，时钟会被放回游戏升不回去的位置。
//   请求档变化计数照记（提频窗口不把两个请求档拼在一起）。
static pthread_mutex_t period_mu = PTHREAD_MUTEX_INITIALIZER;
static struct period_history {
    struct s2a_present_progress progress;
    uint64_t last, requested;
} history;

void s2a_android_session_period_reset(void) {
    pthread_mutex_lock(&period_mu);
    history = (struct period_history){0};
    pthread_mutex_unlock(&period_mu);
}
void s2a_android_session_period_pause(void) {
    pthread_mutex_lock(&period_mu);
    history.last = 0;
    history.progress.changes++;   // 短暂离开又回来，监控线程可能没看见门关闭
    pthread_mutex_unlock(&period_mu);
}

uint64_t s2a_android_session_frame(uint64_t period, uint64_t now) {
    if (period && period < S2A_ANDROID_PERIOD_FLOOR_NS) period = S2A_ANDROID_PERIOD_FLOOR_NS;
    pthread_mutex_lock(&period_mu);
    struct period_history *h = &history;
    uint64_t dt = h->last && now > h->last ? now - h->last : 0;
    h->last = now;
    h->progress.frames++;
    if (period != h->requested) {
        h->requested = period;
        h->progress.changes++;
    }
    if (period && (!h->progress.period_ns || period < h->progress.period_ns)) h->progress.period_ns = period;
    pthread_mutex_unlock(&period_mu);
    return dt;
}

struct s2a_present_progress s2a_android_session_progress(void) {
    pthread_mutex_lock(&period_mu);
    struct s2a_present_progress p = history.progress;
    if (!history.requested) p.period_ns = 0;   // 无上限暂停判定，保留最近有效目标
    pthread_mutex_unlock(&period_mu);
    if (p.period_ns) p.period_ns = s2a_android_limit_frame_period(p.period_ns);
    return p;
}
