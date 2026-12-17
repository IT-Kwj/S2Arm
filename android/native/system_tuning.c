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

// 取图会在游戏第一次指定交换间隔之前调用 present_period；它不能证明出过一帧。
// 只有被接受的帧参与估计。切到更快的请求档只要持续 1 秒就应追回，即使当前帧率不足。
// 较慢档先给调频器 15 秒追回机会，期间平均达到该档 98% 才认作稳定的目标变更。
#define FAST_CONFIRM_NS 1000000000ull
#define SLOW_CONFIRM_NS 15000000000ull
static pthread_mutex_t period_mu = PTHREAD_MUTEX_INITIALIZER;
static struct period_history {
    struct s2a_present_progress progress;
    uint64_t last, requested, since, samples;
} history;

void s2a_android_session_period_reset(void) {
    pthread_mutex_lock(&period_mu);
    history = (struct period_history){0};
    pthread_mutex_unlock(&period_mu);
}
void s2a_android_session_period_pause(void) {
    pthread_mutex_lock(&period_mu);
    history.last = history.since = history.samples = 0;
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
        h->samples = h->since = 0;
    }
    uint64_t target = h->progress.period_ns;
    if (!target) h->progress.period_ns = period;
    else if (period && period != target) {
        if (!dt || dt >= 1000000000ull) {
            h->since = now;
            h->samples = 0;
        } else {
            if (!h->since) h->since = now - dt;
            h->samples++;
            uint64_t span = now - h->since;
            if (period < target && span >= FAST_CONFIRM_NS) h->progress.period_ns = period;
            if (period > target && span >= SLOW_CONFIRM_NS) {
                if (h->samples * period * 100 >= span * 98) h->progress.period_ns = period;
                h->since = now;
                h->samples = 0;
            }
        }
    }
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
