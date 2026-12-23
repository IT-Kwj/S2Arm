// 异步回放队列（graphics/nvn/gfx/nvn/nvn_aq.inc）等空位单测：队列满时两个入队者同时等空位，回来必须重查（issue #354）。
//   真机：回放线程 q=NULL 崩溃（nvn_hle_queue_enter ← nvn_be_submit ← aq_main），崩前队列最深正好 AQ_CAP。
//   形状：A 等空位、在等的间隙放锁；回放线程做完一项空出一格；B 拿锁、入队、又满；A 回来按放锁前算的水位以为有空位，再入队一项，
//     越过容量，写进回放线程此刻正在做（没持锁）的那一格。回放线程做完后清掉这一格，转一圈回来当成 q=0 的提交回放。
//   这里用 AQ_CAP = 4、门闸卡住回放，把这个时序做成确定的：A 在安全点里停住，等 B 入队完再回去。
//   ① A 拿到入队资格时队列没满（排着的 < AQ_CAP）；② 6 项按入队顺序回放、每项的队列指针与句柄都完好；③ 回放线程只看到非空队列。
//   负对照 -DAQ_MUTANT_ROOM_ONCE（等空位只等一次、回来不重查）① 必红。
#define AQ_CAP 4
#include "s2a_t_result.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
static pthread_mutex_t g_sub_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static _Atomic int g_gate[8];   // g_gate[id] = 1：放行回放第 id 项（id 1、2 由测试控制，其余默认放行）
static _Atomic int g_seq[16], g_nseq, g_bad_item;
static void aq_hook_thread_start(void) {}
static void aq_hook_busy(void) {}
static void aq_hook_idle(void) {}
static void aq_hook_left(void) {}
static void aq_hook_lock_wait_begin(void) {}
static void aq_hook_lock_wait_end(void) {}
static uint64_t aq_hook_now_ns(void) { return now_ns(); }
static uint64_t aq_hook_cpu_ns(void) { return 0; }
static void aq_hook_replay(void *q, const uint64_t *h, int n) {
    if (q != (void *)0x1 || !h || n != 2) { atomic_fetch_add(&g_bad_item, 1); return; }   // 真机上这里是 q=NULL 崩溃
    int id = (int)h[0];
    if (id > 0 && id < 8) { uint64_t t0 = now_ns(); while (!atomic_load(&g_gate[id]) && now_ns() - t0 < 3000000000ull) usleep(100); }
    int i = atomic_fetch_add(&g_nseq, 1); if (i < 16) g_seq[i] = id;
}
static _Thread_local int t_is_a;
static _Atomic int g_a_in_sp, g_b_done, g_a_sp_n;
static void aq_hook_wait_safepoint(void) {   // A 第一次在等空位的间隙放锁时停住，等 B 入队完再回去（确定地复现「放锁期间别人占了空位」）
    if (!t_is_a) return;
    if (atomic_fetch_add(&g_a_sp_n, 1)) return;
    atomic_store(&g_a_in_sp, 1);
    uint64_t t0 = now_ns(); while (!atomic_load(&g_b_done) && now_ns() - t0 < 3000000000ull) usleep(100);
}
#define AQ_LOG(...) do { char aq_b_[512]; snprintf(aq_b_, sizeof aq_b_, __VA_ARGS__); } while (0)
#include "../gfx/nvn/nvn_aq.inc"

static uint64_t g_a_depth = 99;   // A 拿到入队资格（sub_lock_at 返回）时排着几项
static void push_id(uint64_t id) { uint64_t h[2] = {id, 0}; aq_enqueue((void *)0x1, h, 2); }
static void *thread_a(void *x) {
    (void)x; t_is_a = 1;
    sub_lock_at(AQ_SITE_SUBMIT);
    g_a_depth = g_aq_enq - g_aq_done;
    if (g_a_depth < AQ_CAP) push_id(6);   // 满了还入队就会越界覆盖（旧代码）：只记下、不真入队，免得测试本身崩
    pthread_mutex_unlock(&g_sub_mu);
    return NULL;
}
static void wait_until(_Atomic int *f, int v) { uint64_t t0 = now_ns(); while (atomic_load(f) != v && now_ns() - t0 < 3000000000ull) usleep(100); }
int main(void) {
    int bad = 0;
    for (int i = 3; i < 8; i++) atomic_store(&g_gate[i], 1);
    aq_on();
    for (uint64_t id = 1; id <= 4; id++) { sub_lock_at(AQ_SITE_SUBMIT); push_id(id); pthread_mutex_unlock(&g_sub_mu); }   // 填满：回放线程卡在第 1 项
    pthread_t a; pthread_create(&a, NULL, thread_a, NULL);
    wait_until(&g_a_in_sp, 1);   // A 在等空位、此刻没持锁
    atomic_store(&g_gate[1], 1);   // 回放线程做完第 1 项，空出一格；第 2 项卡在门闸上
    { uint64_t t0 = now_ns(); for (;;) { aq_lock(); uint64_t d = g_aq_done; pthread_mutex_unlock(&g_sub_mu); if (d >= 1 || now_ns() - t0 > 3000000000ull) break; usleep(100); } }
    sub_lock_at(AQ_SITE_SUBMIT); push_id(5); pthread_mutex_unlock(&g_sub_mu);   // B 占了这一格：队列又满
    atomic_store(&g_b_done, 1);
    usleep(30000);   // 让 A 回去：修好的代码应继续等
    atomic_store(&g_gate[2], 1);
    pthread_join(a, NULL);
    aq_drain();
    int n = atomic_load(&g_nseq), order_ok = n == 6;
    for (int i = 0; i < 6 && order_ok; i++) if (g_seq[i] != i + 1) order_ok = 0;
#define CK(c, ...) do { if (c) { printf("✓ "); } else { printf("✗ "); bad++; } printf(__VA_ARGS__); printf("\n"); } while (0)
    CK(g_a_depth < AQ_CAP, "① 两个入队者同时等空位：A 拿到入队资格时排着 %llu 项（应 < %d，等满时放过锁要回来重查）", (unsigned long long)g_a_depth, AQ_CAP);
    CK(order_ok, "② 回放顺序 = 入队顺序，共 %d 项（应 6）", n);
    CK(!atomic_load(&g_bad_item), "③ 回放线程拿到的项都完好（坏项 %d）", atomic_load(&g_bad_item));
    return S2A_T_RESULT("t_nvn_aq_room", bad);
}
