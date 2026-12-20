// SPDX-License-Identifier: Apache-2.0
// 直接等后端的条件变量。计数在 g_mu 下读写，等到进入 timedwait 才推进票号。
#include "fence_subject.inc"

#define CHECK(tag, expr) do { if (!(expr)) { fprintf(stderr, "RED %s\n", tag); exit(1); } } while (0)
struct waiter {
    uint64_t target, ns;
    pthread_t thread;
    unsigned entries;
    int result;
};
static _Thread_local struct waiter *current;
static unsigned done_broadcasts, other_broadcasts;
static int expire_on_wake;   // 持 g_mu，模拟超时与终态通知同时到达

int __real_pthread_cond_broadcast(pthread_cond_t *);
int __wrap_pthread_cond_broadcast(pthread_cond_t *cv) {
    if (cv == &g_done_cv) ++done_broadcasts;
    if (cv == &g_cv) ++other_broadcasts;
    return __real_pthread_cond_broadcast(cv);
}
int __real_pthread_cond_timedwait(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);
int __wrap_pthread_cond_timedwait(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *ts) {
    CHECK("dedicated", current && cv == &g_done_cv && mu == &g_mu);
    ++current->entries;
    int result = __real_pthread_cond_timedwait(cv, mu, ts);
    return expire_on_wake ? ETIMEDOUT : result;
}
static void *wait_main(void *arg) {
    current = arg;
    current->result = fence_wait_impl(current->target, current->ns, NULL).code;
    return NULL;
}
static void registered(struct waiter *w, unsigned n) {
    uint64_t end = now_ns() + 3000000000ull;
    for (;;) {
        pthread_mutex_lock(&g_mu);
        int ready = w->entries >= n;
        pthread_mutex_unlock(&g_mu);
        if (ready) return;
        CHECK("registration", now_ns() < end);
        sched_yield();
    }
}
static void start(struct waiter *w, uint64_t v, uint64_t ms) {
    *w = (struct waiter){.target = v, .ns = ms * 1000000ull};
    CHECK("create", !pthread_create(&w->thread, NULL, wait_main, w));
    registered(w, 1);
}
static void finish(struct waiter *w, int expected) {
    CHECK("join", !pthread_join(w->thread, NULL));
    CHECK("result", w->result == expected);
}
static void advance(uint64_t v, uint64_t min, unsigned wake) {
    pthread_mutex_lock(&g_mu);
    CHECK("minimum", g.min_waiter_target == min);
    unsigned before = done_broadcasts;
    g.completed = v;
    fence_notify_locked(0);
    pthread_cond_broadcast(&g_cv); // 忙段结束、入队等旧通知
    CHECK("threshold", done_broadcasts == before + wake);
    pthread_mutex_unlock(&g_mu);
}

int main(void) {
    pthread_condattr_t attr;
    CHECK("clock", !pthread_condattr_init(&attr) && !pthread_condattr_setclock(&attr, CLOCK_MONOTONIC));
    CHECK("conds", !pthread_cond_init(&g_cv, &attr) && !pthread_cond_init(&g_done_cv, &attr));
    pthread_condattr_destroy(&attr);
    g_open = 1;
    uint64_t tickets[] = {2, 4, 6, 7, 8, 10, 11, 12, UINT64_MAX};
    g.submitted = tickets;
    g.nsub = sizeof tickets / sizeof *tickets;
    struct waiter a, b, c;
    start(&a, 4, 6000);
    start(&b, 2, 6000);
    start(&c, 2, 6000);
    advance(1, 2, 0);
    advance(2, 2, 1);
    finish(&b, NVN_GPU_OK);
    finish(&c, NVN_GPU_OK);
    registered(&a, 2);
    advance(3, 4, 0);
    advance(4, 4, 1);
    finish(&a, NVN_GPU_OK);

    start(&a, 6, 6000);
    start(&b, 7, 20);
    finish(&b, NVN_GPU_E_TIMEOUT);
    advance(6, 6, 1); // 高票超时不能抹掉低票
    finish(&a, NVN_GPU_OK);
    start(&a, 8, 6000);
    start(&b, 7, 20);
    finish(&b, NVN_GPU_E_TIMEOUT);
    advance(7, 7, 1); // 低票超时只多一次广播，高票重新登记
    registered(&a, 2);
    advance(8, 8, 1);
    finish(&a, NVN_GPU_OK);

    start(&a, 10, 6000);
    start(&b, 11, 6000);
    start(&c, 12, 6000);
    unsigned before = other_broadcasts, done = done_broadcasts;
    pthread_mutex_lock(&g_mu);
    signal_failed_locked(&g, 11);
    pthread_mutex_unlock(&g_mu);
    CHECK("failure", other_broadcasts > before && done_broadcasts > done);
    finish(&b, NVN_GPU_E_FAILED);
    finish(&c, NVN_GPU_E_FAILED);
    registered(&a, 2);
    advance(10, 10, 1);
    finish(&a, NVN_GPU_OK);

    g.failed = 0;
    start(&a, UINT64_MAX, 6000);
    advance(11, UINT64_MAX, 0);
    before = other_broadcasts;
    done = done_broadcasts;
    probe_device_lost();
    CHECK("device", other_broadcasts > before && done_broadcasts > done);
    finish(&a, NVN_GPU_E_DEVICE);
    CHECK("clear", !g.min_waiter_target);
    g.device_lost = 0;
    start(&a, 12, 6000);
    pthread_mutex_lock(&g_mu);
    expire_on_wake = 1;
    g.failed = 12;
    terminal_notify_locked();
    pthread_mutex_unlock(&g_mu);
    finish(&a, NVN_GPU_E_FAILED);
    g.failed = 0;
    start(&a, 12, 6000);
    pthread_mutex_lock(&g_mu);
    g.closing = 1;
    fence_notify_locked(1);
    pthread_mutex_unlock(&g_mu);
    finish(&a, NVN_GPU_E_STOPPED);
    CHECK("closing", !g.fence_waiters && fence_wait_impl(12, 0, NULL).code == NVN_GPU_E_STOPPED);
    g.closing = 0;
    g.stop = 1;
    CHECK("stop", fence_wait_impl(1, 0, NULL).code == NVN_GPU_E_STOPPED);
    pthread_cond_destroy(&g_cv);
    pthread_cond_destroy(&g_done_cv);
    puts("✓ fence_wait_impl 多目标、同票、超时、失败下界、丢设备双播");
    return 0;
}
