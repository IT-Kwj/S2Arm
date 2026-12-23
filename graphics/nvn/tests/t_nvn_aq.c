// 异步回放队列核心（graphics/nvn/gfx/nvn/nvn_aq.inc）单测：假回放按项记序，两条线程同时取提交锁。
//   ① 回放顺序 = 入队顺序；② 提交点（sub_lock_at(AQ_SITE_SUBMIT)）不跑空：提交线程能连着压多项（重叠跨过多次提交）；
//     其余点（sub_lock）拿到提交锁时，已入队的都已回放完（跑空）——「上屏」线程核。负对照 -DAQ_MUTANT_SUBMIT_DRAIN（提交点也跑空）② 必红；
//   ③ aq_drain 返回时全部回放完；④ busy / idle 包住每次回放，在途调用每项交还一次。
//   ⑤ 停世界不互等：回放线程 busy 时撞上「停世界」，要等游戏线程确认；游戏线程正在 sub_lock 里等跑空，必须在等的间隙过安全点确认（真机 11-29 abort 的形状）。
//   ⑥ 回放中停驻不卡取锁者：回放线程在回放里（包边界安全点）停驻等确认，游戏线程此刻去取提交锁——锁必须没被回放线程持着，
//     它才能进等跑空的间隙确认（真机 11-29 第二局的形状）。
//   ⑦ FenceSync 挂在排队项后面：不等回放就返回；之后 SyncWait（先 aq_drain）读到的是那次提交的栅栏，连挂两件按序做。
//   ⑧ 查状态（aq_drain_if_deferred 后读）读到发布后的值；⑨ 跨队列等待（先 aq_drain）看到已发布。
//   上屏挂在排队项后面：⑩ 上屏入队后马上取图（取图先跑空）看到交出后的「屏上那张」；⑪ 连续两帧上屏：
//     次序必须是 回放 F1 → 上屏 P1 → 回放 F2 → 上屏 P2（第二帧提交取锁先跑空，第二次上屏等第一次做完）；⑫ 上屏与 SyncWait 交错：先栅栏后上屏、栅栏值是这一帧的。
//   ⑭ 最多压一帧：入队第二次上屏时，第一次上屏那项必须已做完。负对照 -DAQ_MUTANT_NO_FRAME_BOUND 必红。
//   ⑮ 取图只等到最近一次上屏那项，不等它后面已入队的下一帧提交。负对照 -DAQ_MUTANT_ACQ_FULL_DRAIN 必红。
//   ㉑ 取图按要交出的那张图上一次上屏那项的序号等（aq_wait_present_seq）：那项已做完就不等最近一次上屏；没做完就等到它。
//     负对照 -DAQ_MUTANT_ACQ_LAST_PRESENT（照旧等到最近一次上屏）、-DAQ_MUTANT_ACQ_SEQ_SKIP（一律不等）必红。
//   ⑯ 事项里停驻不卡取锁者：回放线程做一件挂着的事（上屏 / 栅栏发布）时撞上停世界、在里面停驻，游戏线程此刻去取提交锁——锁必须没被回放线程持着，
//     它才能进等跑空的间隙确认（12-03 真机 f2c-archaq1 abort 的形状）。负对照 -DAQ_MUTANT_FN_HOLD_LOCK（事项持锁做）必红。
//   ⑰ 取锁争用登记安全等待：别的线程持着提交锁时，取锁者在阻塞期间是「登记着」的，拿到锁后撤销；无争用不登记。负对照 -DAQ_MUTANT_PLAIN_LOCK（直接阻塞）必红。
//   ⑳ 撤销等锁登记时不持提交锁（持锁撤销 = 有停世界时持着提交锁停驻）。负对照 -DAQ_MUTANT_END_HOLDING（拿到锁再撤销）必红。
//   ⑱ aq_call：事在回放线程上做、做完才返回，排在已入队的提交之后（Finish 用）。负对照 -DAQ_MUTANT_CALL_NO_WAIT 必红。
//   ⑲ 登记改动按提交顺序生效（hle_nvn.c reg_tex_ord / reg_samp_ord / unreg_tex_range_ord 用 aq_run_after）：提交 P 在回放时读登记，
//     提交之后、回放之前改登记，P 读到的必须是改前的值，跑空后登记是新值。负对照 -DT_MUTANT_REG_NOW（改登记当场生效）必红。
//   ⑬ 按水位：SyncWait 等的是更早一帧、已发布的栅栏时不等排着的回放（立刻返回、值不变）；等的是挂着的栅栏时照样等到发布。
//     负对照：-DT_MUTANT_SW_SKIP 挂着的也不等，⑬ 必红。
//     负对照：-DT_MUTANT_ACQ_NO_DRAIN 取图不跑空，⑩ 必红；-DAQ_MUTANT_DEFER_NOW 不挂、当场做，⑪⑫ 必红。
//   负对照：-DAQ_MUTANT_DEFER_NOW 不挂、当场用旧栅栏发布，⑦ 必红；-DT_MUTANT_QUERY_NO_DRAIN 查状态不先等，⑧ 必红；-DT_MUTANT_XQ_NO_DRAIN 跨队列不先跑空，⑨ 必红。
//   -DAQ_MUTANT_HOLD_LOCK 回放时持提交锁，⑥ 必红；-DAQ_MUTANT_NO_DRAIN 编出的 sub_lock 不等跑空，② 必红；-DAQ_MUTANT_NO_SAFEPOINT 等跑空时不过安全点，⑤ 必红（mk 里反着判）。
#include "s2a_t_result.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
static pthread_mutex_t g_sub_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_busy, g_bad_busy, g_left, g_threads;
static _Atomic int g_stopworld, g_acked, g_deadlock, g_parked;
static uint64_t g_seq[4096]; static _Atomic int g_nseq;
static _Atomic uint64_t g_enq, g_done;   // 入队数 / 回放完数
static void aq_hook_thread_start(void) { atomic_fetch_add(&g_threads, 1); }
static uint64_t aq_hook_now_ns(void);
static void aq_hook_busy(void) {
    if (atomic_load(&g_stopworld)) {   // 模拟停世界：参与者在 busy 里停到事务结束，事务要等游戏线程确认（最多 2 秒，超时 = 互等）
        uint64_t t0 = aq_hook_now_ns(); atomic_store(&g_parked, 1);
        while (!atomic_load(&g_acked)) { if (aq_hook_now_ns() - t0 > 2000000000ull) { atomic_store(&g_deadlock, 1); break; } usleep(100); }
        atomic_store(&g_stopworld, 0); atomic_store(&g_parked, 0);
    }
    if (atomic_exchange(&g_busy, 1)) atomic_fetch_add(&g_bad_busy, 1);
}
static void aq_hook_idle(void) { if (!atomic_exchange(&g_busy, 0)) atomic_fetch_add(&g_bad_busy, 1); }
static _Atomic int g_park_in_replay, g_park_deadlock, g_park_in_fn, g_fn_deadlock;
static _Atomic uint64_t g_last_fence, g_slow_id;
enum { REG_PROBE = 900000 }; static _Atomic int g_reg5, g_reg_seen;   // ⑲ 模拟登记表的一项（hle_nvn.c reg_tex_ord）
static _Atomic uint64_t g_ev[64]; static _Atomic int g_nev, g_ev_on;   // 上屏次序：回放 = 项号，上屏 = 1000 + 项号，栅栏发布 = 2000 + 栅栏值
static void ev_note(uint64_t v) { if (!atomic_load(&g_ev_on)) return; int i = atomic_fetch_add(&g_nev, 1); if (i < 64) g_ev[i] = v; }   // 模拟后端：每回放一项，「最近一次提交的栅栏」= 这一项的号；号 = g_slow_id 的那项回放 20 毫秒
static void aq_hook_replay(void *q, const uint64_t *h, int n) {
    (void)q;
    if (atomic_load(&g_park_in_replay)) {   // 模拟回放里撞上停世界：包边界安全点停驻，等游戏线程确认（最多 2 秒）
        uint64_t t0 = aq_hook_now_ns(); atomic_store(&g_parked, 1);
        while (!atomic_load(&g_acked)) { if (aq_hook_now_ns() - t0 > 2000000000ull) { atomic_store(&g_park_deadlock, 1); break; } usleep(100); }
        atomic_store(&g_park_in_replay, 0); atomic_store(&g_stopworld, 0); atomic_store(&g_parked, 0);
    }
    if (!atomic_load(&g_busy)) atomic_fetch_add(&g_bad_busy, 1);   // 回放必须在 busy 之内
    usleep(200);   // 让游戏线程真的跑在前面，制造重叠
    if (n > 0 && h[0] == atomic_load(&g_slow_id)) usleep(20000);
    if (n > 0 && h[0] == REG_PROBE) atomic_store(&g_reg_seen, atomic_load(&g_reg5));   // ⑲ 回放这一项时读「登记」
    if (n > 0) { int i = atomic_fetch_add(&g_nseq, 1); if (i < 4096) g_seq[i] = h[0]; atomic_store(&g_last_fence, h[0]); ev_note(h[0]); }
    atomic_fetch_add(&g_done, 1);
}
static void aq_hook_left(void) { atomic_fetch_add(&g_left, 1); }
static _Atomic int g_lw_begin, g_lw_end, g_lw_in;   // 取锁争用时的安全等待登记（aq_lock）：次数，及「登记着」的状态
static void aq_hook_lock_wait_begin(void) { atomic_fetch_add(&g_lw_begin, 1); atomic_store(&g_lw_in, 1); }
static _Atomic int g_lw_end_holding;   // ⑳ 撤销登记时提交锁还被占着的次数（撤销要过屏障，可能停驻 / 等核：不许持着锁做）
static void aq_hook_lock_wait_end(void) {
    atomic_fetch_add(&g_lw_end, 1); atomic_store(&g_lw_in, 0);
    // 提交锁在 main 开头改成检错型：本线程持着时再取回 EDEADLK（别的线程持着就等它放，不误判）
    if (pthread_mutex_lock(&g_sub_mu) == EDEADLK) atomic_fetch_add(&g_lw_end_holding, 1); else pthread_mutex_unlock(&g_sub_mu);
}
static _Atomic int g_wait_sp;
static void aq_hook_wait_safepoint(void) { atomic_fetch_add(&g_wait_sp, 1); if (atomic_load(&g_stopworld) || atomic_load(&g_park_in_replay) || atomic_load(&g_park_in_fn)) atomic_store(&g_acked, 1); }
static uint64_t aq_hook_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static uint64_t aq_hook_cpu_ns(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
#define AQ_LOG(...) do { char aq_b_[512]; snprintf(aq_b_, sizeof aq_b_, __VA_ARGS__); } while (0)
#include "../gfx/nvn/nvn_aq.inc"

enum { N = 300 };
static void park_fn(void *a, void *b) {   // 模拟挂着的事里撞上停世界：停驻等游戏线程确认（最多 2 秒，超时 = 互等）
    (void)a; (void)b; uint64_t t0 = aq_hook_now_ns(); atomic_store(&g_parked, 1);
    while (!atomic_load(&g_acked)) { if (aq_hook_now_ns() - t0 > 2000000000ull) { atomic_store(&g_fn_deadlock, 1); break; } usleep(100); }
    atomic_store(&g_park_in_fn, 0); atomic_store(&g_parked, 0);
}
// 模拟同步对象：FenceSync 的发布 = 把「最近一次提交的栅栏」写进去；按发布顺序记一笔
static _Atomic uint64_t g_sync_a, g_sync_b; static _Atomic int g_pub_order[4], g_npub;
static void fence_now(void *a, void *b) { (void)b; atomic_store((_Atomic uint64_t *)a, atomic_load(&g_last_fence)); int i = atomic_fetch_add(&g_npub, 1); if (i < 4) g_pub_order[i] = (_Atomic uint64_t *)a == &g_sync_a ? 1 : 2; }
static uint64_t query_status(_Atomic uint64_t *s) {   // 同 hle_nvn.c 的读同步对象：先等它挂着的发布做完
#ifndef T_MUTANT_QUERY_NO_DRAIN
    aq_drain_if_deferred((void *)s);
#endif
    return atomic_load(s);
}
static _Atomic uint64_t g_shown;   // 模拟窗口「屏上那张」：上屏做完时置成这一帧的号
static void present_model(void *a, void *b) { (void)b; uint64_t id = (uint64_t)(uintptr_t)a; atomic_store(&g_shown, id); ev_note(1000 + id); }
static void fence_model(void *a, void *b) { (void)b; uint64_t v = atomic_load(&g_last_fence); atomic_store((_Atomic uint64_t *)a, v); ev_note(2000 + v); }
static uint64_t acquire_model(void) {   // 同 hle_nvn.c nvnWindowAcquireTexture：先等到上一次上屏
#ifndef T_MUTANT_ACQ_NO_DRAIN
    aq_drain_present();
#endif
    return atomic_load(&g_shown);
}
static uint64_t syncwait_model(_Atomic uint64_t *s) {   // 同 hle_nvn.c nvnSyncWait：只在这个对象挂着时才等
#ifndef T_MUTANT_SW_SKIP
    aq_drain_if_deferred((void *)s);
#endif
    return atomic_load(s);
}
static uint64_t xq_wait_published(_Atomic uint64_t *s) {   // 同 QueueWaitSync：先跑空
#ifndef T_MUTANT_XQ_NO_DRAIN
    aq_drain();
#endif
    return atomic_load(s);
}
static _Atomic uint64_t g_submit_backlog_max; static _Atomic int g_stale_present, g_present_iters, g_stop;
static void *presenter(void *x) {
    (void)x;
    while (!atomic_load(&g_stop)) {
        sub_lock();
        if (atomic_load(&g_done) != atomic_load(&g_enq)) atomic_fetch_add(&g_stale_present, 1);   // 持锁时还有没回放的项
        atomic_fetch_add(&g_present_iters, 1);
        pthread_mutex_unlock(&g_sub_mu);
        usleep(150);
    }
    return NULL;
}
void *lw_body(void *x) { (void)x; aq_lock(); pthread_mutex_unlock(&g_sub_mu); return NULL; }
void set_reg(void *a, void *b) { (void)b; atomic_store(&g_reg5, (int)(intptr_t)a); }
void call_fn(void *a, void *b) { usleep(5000); *(pthread_t *)b = pthread_self(); atomic_store((_Atomic int *)a, 1); }
int main(void) {
    { pthread_mutexattr_t ma; pthread_mutexattr_init(&ma); pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_ERRORCHECK); pthread_mutex_init(&g_sub_mu, &ma); pthread_mutexattr_destroy(&ma); }   // ⑳ 探针用（起任何线程之前）
    int bad = 0;
    pthread_t p; pthread_create(&p, NULL, presenter, NULL);
    for (uint64_t i = 1; i <= N; i++) {
        aq_on();
        sub_lock_at(AQ_SITE_SUBMIT);
        { uint64_t bl = atomic_load(&g_enq) - atomic_load(&g_done); if (bl > atomic_load(&g_submit_backlog_max)) atomic_store(&g_submit_backlog_max, bl); }   // 拿锁时还排着几项没回放
        uint64_t h[2] = {i, 0};
        if (!aq_enqueue((void *)0x1, h, 2)) { printf("✗ 入队失败\n"); return 1; }
        atomic_fetch_add(&g_enq, 1);
        pthread_mutex_unlock(&g_sub_mu);
    }
    aq_drain();
    uint64_t after = atomic_load(&g_done);
    atomic_store(&g_stop, 1); pthread_join(p, NULL);   // ⑤⑥ 只留主线程一个取锁者，确认只能来自它（确定性）
    // ⑤：停世界撞上「游戏线程等跑空、回放线程停在 busy」
    atomic_store(&g_stopworld, 1);
    { sub_lock(); uint64_t h[2] = {N + 1, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    { uint64_t w0 = aq_hook_now_ns(); while (!atomic_load(&g_parked) && aq_hook_now_ns() - w0 < 2000000000ull) usleep(50); }   // 等回放线程进 busy 停驻
    uint64_t ts = aq_hook_now_ns(); sub_lock(); pthread_mutex_unlock(&g_sub_mu); uint64_t waited = aq_hook_now_ns() - ts;
    // ⑥：回放里停驻时游戏线程去取锁
    atomic_store(&g_acked, 0); atomic_store(&g_park_in_replay, 1);
    { sub_lock(); uint64_t h[2] = {N + 2, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    { uint64_t w0 = aq_hook_now_ns(); while (!atomic_load(&g_parked) && aq_hook_now_ns() - w0 < 2000000000ull) usleep(50); }   // 等回放线程进回放、停驻
    uint64_t ts2 = aq_hook_now_ns(); sub_lock(); pthread_mutex_unlock(&g_sub_mu); uint64_t waited2 = aq_hook_now_ns() - ts2;
    // ⑦⑧⑨：FenceSync 挂在排队项后面
    const uint64_t X = N + 3; atomic_store(&g_slow_id, X); atomic_store(&g_sync_a, 0); atomic_store(&g_sync_b, 0);
    { sub_lock(); uint64_t h[2] = {X, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    uint64_t tf = aq_hook_now_ns(); aq_run_after(fence_now, (void *)&g_sync_a, NULL, AQ_SITE_XQ); aq_run_after(fence_now, (void *)&g_sync_b, NULL, AQ_SITE_XQ); uint64_t fence_ns = aq_hook_now_ns() - tf;
    uint64_t q_status = query_status(&g_sync_a);   // ⑧
    aq_drain(); uint64_t wait_val = atomic_load(&g_sync_b);   // ⑦ SyncWait
    { sub_lock(); uint64_t h[2] = {X + 1, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    atomic_store(&g_sync_a, 0); aq_run_after(fence_now, (void *)&g_sync_a, NULL, AQ_SITE_XQ);
    uint64_t xq_val = xq_wait_published(&g_sync_a);   // ⑨
    aq_drain();
    // ⑩⑪⑫：上屏挂在排队项后面
    const uint64_t F1 = N + 5, F2 = N + 6, F3 = N + 7; atomic_store(&g_slow_id, F1); atomic_store(&g_nev, 0); atomic_store(&g_ev_on, 1);
    { sub_lock(); uint64_t h[2] = {F1, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    aq_run_present(present_model, (void *)(uintptr_t)F1);
    uint64_t acq1 = acquire_model();   // ⑩
    { sub_lock(); uint64_t h[2] = {F2, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    aq_run_present(present_model, (void *)(uintptr_t)F2);
    aq_drain();
    int n11 = atomic_load(&g_nev); uint64_t e11[4] = {0}; for (int i = 0; i < 4 && i < n11; i++) e11[i] = g_ev[i];
    atomic_store(&g_nev, 0); _Atomic uint64_t sync3 = 0;
    { sub_lock(); uint64_t h[2] = {F3, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    aq_run_after(fence_model, (void *)&sync3, NULL, AQ_SITE_XQ);
    aq_run_present(present_model, (void *)(uintptr_t)F3);
    aq_drain(); uint64_t sw3 = atomic_load(&sync3);   // ⑫ SyncWait
    int n12 = atomic_load(&g_nev); uint64_t e12[3] = {0}; for (int i = 0; i < 3 && i < n12; i++) e12[i] = g_ev[i];
    atomic_store(&g_ev_on, 0);
    // ⑬：旧栅栏（已发布）不等排着的回放；新挂的栅栏照样等到发布
    const uint64_t F4 = N + 8; _Atomic uint64_t old_sync = 0, new_sync = 0;
    aq_run_after(fence_model, (void *)&old_sync, NULL, AQ_SITE_XQ);   // 没排着的：当场发布（值 = F3）
    atomic_store(&g_slow_id, F4);
    { sub_lock(); uint64_t h[2] = {F4, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    aq_run_after(fence_model, (void *)&new_sync, NULL, AQ_SITE_XQ);
    uint64_t t13 = aq_hook_now_ns(); uint64_t old_v = syncwait_model(&old_sync); uint64_t old_ns = aq_hook_now_ns() - t13;
    uint64_t new_v = syncwait_model(&new_sync);
    aq_drain();
    // ⑭：入队第二次上屏时第一次上屏已做完（F5 回放 20 毫秒）
    const uint64_t F5 = N + 9, F6 = N + 10, F7 = N + 11, F8 = N + 12;
    atomic_store(&g_slow_id, F5);
    { sub_lock_at(AQ_SITE_SUBMIT); uint64_t h[2] = {F5, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    aq_run_present(present_model, (void *)(uintptr_t)F5);
    { sub_lock_at(AQ_SITE_SUBMIT); uint64_t h[2] = {F6, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    aq_run_present(present_model, (void *)(uintptr_t)F6);
    uint64_t shown14 = atomic_load(&g_shown);   // 第二次上屏入队返回时：第一次那项必须已做完
    aq_drain();
    // ⑮：取图只等到最近一次上屏那项，不等后面排着的下一帧提交（F8 回放 20 毫秒）
    { sub_lock_at(AQ_SITE_SUBMIT); uint64_t h[2] = {F7, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    aq_run_present(present_model, (void *)(uintptr_t)F7);
    atomic_store(&g_slow_id, F8);
    { sub_lock_at(AQ_SITE_SUBMIT); uint64_t h[2] = {F8, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    uint64_t t15 = aq_hook_now_ns(); uint64_t acq15 = acquire_model(); uint64_t acq15_ns = aq_hook_now_ns() - t15;
    aq_drain();
    // ㉑：取图按要交出的那张图上一次上屏的序号等（hle_nvn.c aq_present_wait_tex）。图 A 上屏 Pa、再画一帧 Gb（回放 20 毫秒）、图 B 上屏 Pb；
    //   取图 A：Pa 已做完，不等 Pb（Pb 还在 Gb 后面排着）；取图 B：等到 Pb 做完
    const uint64_t Ga = N + 40, Gb = N + 41;
    { sub_lock_at(AQ_SITE_SUBMIT); uint64_t h[2] = {Ga, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    const uint64_t seq_a = aq_run_present(present_model, (void *)(uintptr_t)Ga);
    atomic_store(&g_slow_id, Gb);
    { sub_lock_at(AQ_SITE_SUBMIT); uint64_t h[2] = {Gb, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    const uint64_t seq_b = aq_run_present(present_model, (void *)(uintptr_t)Gb);   // 入队时等 Pa 做完（最多压一帧）
    uint64_t t21 = aq_hook_now_ns(); aq_wait_present_seq(seq_a); const uint64_t a21_ns = aq_hook_now_ns() - t21, a21_shown = atomic_load(&g_shown);
    aq_wait_present_seq(seq_b); const uint64_t b21_shown = atomic_load(&g_shown);
    aq_drain(); atomic_store(&g_slow_id, 0);
    // ⑯：回放线程在挂着的事里停驻时，游戏线程取锁
    atomic_store(&g_acked, 0); atomic_store(&g_park_in_fn, 1); atomic_store(&g_slow_id, 0);
    { sub_lock_at(AQ_SITE_SUBMIT); uint64_t h[2] = {N + 13, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    aq_run_after(park_fn, NULL, NULL, AQ_SITE_XQ);
    { uint64_t w0 = aq_hook_now_ns(); while (!atomic_load(&g_parked) && aq_hook_now_ns() - w0 < 2000000000ull) usleep(50); }
    uint64_t t16 = aq_hook_now_ns(); sub_lock(); pthread_mutex_unlock(&g_sub_mu); uint64_t waited16 = aq_hook_now_ns() - t16;
    // ⑰：持锁者占着提交锁时取锁
    static _Atomic int lw_seen_in; int lw_b0 = atomic_load(&g_lw_begin);
    { struct timespec ts0; (void)ts0; }
    pthread_mutex_lock(&g_sub_mu);   // 本线程充当持锁者
    pthread_t lw_t; static _Atomic int lw_got;
    struct lw_arg { int dummy; } la = {0};
    void *lw_body(void *x);
    pthread_create(&lw_t, NULL, lw_body, &la);
    { uint64_t w0 = aq_hook_now_ns(); while (!atomic_load(&g_lw_in) && aq_hook_now_ns() - w0 < 500000000ull) usleep(100); }
    atomic_store(&lw_seen_in, atomic_load(&g_lw_in));
    pthread_mutex_unlock(&g_sub_mu); pthread_join(lw_t, NULL);
    int lw_b1 = atomic_load(&g_lw_begin), lw_e1 = atomic_load(&g_lw_end);
    aq_lock(); pthread_mutex_unlock(&g_sub_mu);   // 无争用：不登记
    int lw_b2 = atomic_load(&g_lw_begin);
    // ⑱：aq_call 在回放线程上做、做完才返回
    static _Atomic int call_done; static pthread_t call_thr;
    void call_fn(void *a, void *b);
    atomic_store(&g_slow_id, N + 14);
    { sub_lock_at(AQ_SITE_SUBMIT); uint64_t h[2] = {N + 14, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
    aq_call(call_fn, (void *)&call_done, (void *)&call_thr, AQ_SITE_FINISH);
    int call_ret_done = atomic_load(&call_done); int call_on_other = !pthread_equal(call_thr, pthread_self());
    uint64_t call_after_submit = atomic_load(&g_last_fence);
    // ⑲：提交之后、回放之前改登记
    atomic_store(&g_reg5, 1); atomic_store(&g_reg_seen, 0); atomic_store(&g_slow_id, REG_PROBE);
    { sub_lock_at(AQ_SITE_SUBMIT); uint64_t h[2] = {REG_PROBE, 0}; aq_enqueue((void *)0x1, h, 2); atomic_fetch_add(&g_enq, 1); pthread_mutex_unlock(&g_sub_mu); }
#ifndef T_MUTANT_REG_NOW
    aq_run_after(set_reg, (void *)(intptr_t)2, NULL, AQ_SITE_OTHER);
#else
    set_reg((void *)(intptr_t)2, NULL);
#endif
    aq_drain(); int reg_seen = atomic_load(&g_reg_seen), reg_final = atomic_load(&g_reg5);
    int order_ok = atomic_load(&g_nseq) == N + 17; for (int i = 0; i < N && order_ok; i++) if (g_seq[i] != (uint64_t)(i + 1)) order_ok = 0;
#define CK(c, ...) do { if (c) { printf("✓ "); } else { printf("✗ "); bad++; } printf(__VA_ARGS__); printf("\n"); } while (0)
    CK(order_ok, "回放顺序 = 入队顺序（%d 项）", atomic_load(&g_nseq));
    CK(atomic_load(&g_submit_backlog_max) >= 2, "② 提交点不跑空：提交线程拿锁时最多还排着 %llu 项没回放（应 ≥ 2）", (unsigned long long)atomic_load(&g_submit_backlog_max));
    CK(!atomic_load(&g_stale_present), "「上屏」线程拿到提交锁时都已跑空（看见未回放 %d 次，共取锁 %d 次）", atomic_load(&g_stale_present), atomic_load(&g_present_iters));
    CK(after == N, "aq_drain 返回时全部回放完（%llu / %d）", (unsigned long long)after, N);
    CK(!atomic_load(&g_bad_busy), "每次回放都在 busy 与 idle 之间（违例 %d）", atomic_load(&g_bad_busy));
    CK(atomic_load(&g_left) == N + 17, "在途调用每项交还一次（%d / %d）", atomic_load(&g_left), N + 17);
    CK(reg_seen == 1 && reg_final == 2, "⑲ 提交之后改的登记不影响已入队的提交：回放读到 %d（应为改前的 1），跑空后登记 %d（应为 2）", reg_seen, reg_final);
    CK(atomic_load(&lw_seen_in) == 1 && lw_b1 - lw_b0 == 1 && lw_e1 == lw_b1, "⑰ 取锁争用时阻塞期间登记着安全等待、拿到锁后撤销（登记 %d 次）", lw_b1 - lw_b0);
    CK(lw_b2 == lw_b1, "⑰ 无争用取锁不登记");
    CK(atomic_load(&g_lw_end_holding) == 0, "⑳ 撤销等锁登记时不持提交锁（持锁撤销 %d 次；撤销过屏障，持锁停驻会挡住段间重取锁的等跑空者）", atomic_load(&g_lw_end_holding));
    CK(call_ret_done == 1 && call_on_other && call_after_submit == N + 14, "⑱ aq_call 在回放线程上做完才返回、排在已入队提交之后（做完 %d、别的线程 %d、之前的提交 %llu）", call_ret_done, call_on_other, (unsigned long long)call_after_submit);
    CK(!atomic_load(&g_fn_deadlock) && waited16 < 1000000000ull, "⑯ 事项里停驻不卡取锁者：游戏线程拿到锁、在等的间隙确认，用 %.1f 毫秒", (double)waited16 / 1e6);
    CK(shown14 == F5 || shown14 == F6, "⑭ 最多压一帧：第二次上屏入队返回时第一次上屏已做完（屏上 %llu，应为 %llu 或之后的 %llu）", (unsigned long long)shown14, (unsigned long long)F5, (unsigned long long)F6);
    CK(seq_b != 0 && a21_ns < 10000000ull && a21_shown == Ga, "㉑ 取图 A 只等 A 上一次上屏：用 %.2f 毫秒、屏上 %llu（应为 %llu，B 的上屏还排在 20 毫秒的回放后面）、B 上屏序号 %llu",
       (double)a21_ns / 1e6, (unsigned long long)a21_shown, (unsigned long long)Ga, (unsigned long long)seq_b);
    CK(b21_shown == Gb, "㉑ 取图 B 等到 B 上一次上屏做完：屏上 %llu（应为 %llu）", (unsigned long long)b21_shown, (unsigned long long)Gb);
    CK(acq15 == F7 && acq15_ns < 10000000ull, "⑮ 取图只等到上屏那项：屏上 %llu（应为 %llu）、用 %.2f 毫秒（后面排着的提交要 20 毫秒）", (unsigned long long)acq15, (unsigned long long)F7, (double)acq15_ns / 1e6);
    CK(old_v == F3 && old_ns < 5000000ull, "⑬ 等已发布的旧栅栏不等排着的回放（%.2f 毫秒，排着的要 20 毫秒；值 %llu）", (double)old_ns / 1e6, (unsigned long long)old_v);
    CK(new_v == F4, "⑬ 等挂着的栅栏照样等到发布（%llu，应为 %llu）", (unsigned long long)new_v, (unsigned long long)F4);
    CK(acq1 == F1, "⑩ 上屏入队后马上取图：看到交出后的屏上那张（%llu，应为 %llu）", (unsigned long long)acq1, (unsigned long long)F1);
    CK(n11 == 4 && e11[0] == F1 && e11[1] == 1000 + F1 && e11[2] == F2 && e11[3] == 1000 + F2,
       "⑪ 连续两帧上屏次序 回放 F1 → 上屏 P1 → 回放 F2 → 上屏 P2（实际 %llu,%llu,%llu,%llu）", (unsigned long long)e11[0], (unsigned long long)e11[1], (unsigned long long)e11[2], (unsigned long long)e11[3]);
    CK(sw3 == F3 && n12 == 3 && e12[0] == F3 && e12[1] == 2000 + F3 && e12[2] == 1000 + F3,
       "⑫ 上屏与 SyncWait 交错：回放 → 栅栏发布（值为这一帧）→ 上屏，SyncWait 读到 %llu（实际 %llu,%llu,%llu）", (unsigned long long)sw3, (unsigned long long)e12[0], (unsigned long long)e12[1], (unsigned long long)e12[2]);
    CK(fence_ns < 10000000ull, "⑦ FenceSync 不等回放就返回（%.2f 毫秒，排着的那项要回放 20 毫秒）", (double)fence_ns / 1e6);
    CK(wait_val == X, "⑦ FenceSync 后立刻 SyncWait：读到那次提交的栅栏（%llu，应为 %llu）", (unsigned long long)wait_val, (unsigned long long)X);
    CK(g_pub_order[0] == 1 && g_pub_order[1] == 2, "⑦ 连挂两件按挂的顺序发布（%d,%d）", g_pub_order[0], g_pub_order[1]);
    CK(q_status == X, "⑧ FenceSync 后立刻查状态：读到发布后的值（%llu，应为 %llu）", (unsigned long long)q_status, (unsigned long long)X);
    CK(xq_val == X + 1, "⑨ FenceSync 后跨队列等待：看到已发布（%llu，应为 %llu）", (unsigned long long)xq_val, (unsigned long long)(X + 1));
    CK(!atomic_load(&g_park_deadlock) && waited2 < 1000000000ull, "回放中停驻不卡取锁者：游戏线程拿到锁、在等的间隙确认，用 %.1f 毫秒", (double)waited2 / 1e6);
    CK(!atomic_load(&g_deadlock) && waited < 1000000000ull, "停世界撞上等跑空不互等：游戏线程在等的间隙确认，跑空用 %.1f 毫秒", (double)waited / 1e6);
    CK(atomic_load(&g_threads) == 1, "只起一条回放线程（%d）", atomic_load(&g_threads));
    CK(atomic_load(&g_aq_drains) > 0, "真的发生过跑空等待（%llu 次，重叠成立）", (unsigned long long)atomic_load(&g_aq_drains));
    return S2A_T_RESULT("t_nvn_aq", bad);
}
