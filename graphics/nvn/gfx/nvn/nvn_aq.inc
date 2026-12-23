// 异步回放的队列核心：hle_nvn.c 在 S2A_NVN_ASYNC_REPLAY=1 时包含，单测 t_nvn_aq.c / t_nvn_aq_room.c 直接包含。
// 只用 pthread。包含方先提供：提交锁 g_sub_mu；aq_hook_lock_wait_begin / _end（取锁争用时登记 / 撤销宿主安全等待，见下面 aq_lock）；aq_hook_thread_start / _busy / _idle / _replay / _left / _now_ns / _cpu_ns / _wait_safepoint；AQ_LOG(...)。
// 总原则：我们只在游戏自己的同步点上等回放——提交不等，等栅栏 / Finish / 等事件 / 跨队列 / 取图才等，而且只等到所需的那一项（水位），不等整条队列。
// 语义：
//   · 环形队列（AQ_CAP 项），项有两种：一次提交（句柄数组拷贝），或一件「回放到这里时持锁做」的事（栅栏发布、上屏，aq_run_after 挂的）。
//     每项入队时拿一个递增序号；回放线程按序做完一项就把 g_aq_done 推到它的序号。g_aq_enq = 最后入队的序号。顺序与同步回放逐项相同。
//   · 提交点（sub_lock_at(AQ_SITE_SUBMIT)）只取锁、不跑空；队列满了才等出一个空位。游戏线程与回放线程的重叠因此跨过多次提交。
//   · 其余取锁点（sub_lock_at 其它 site）拿锁后跑空到 g_aq_enq 再往下：持锁的人看到的回放核心状态与同步回放相同。
//   · 回放线程回放提交时不持提交锁：取锁者要么只入队（提交点，不碰回放核心状态），要么先跑空（其它点），所以回放与持锁临界区不会同时碰回放核心。
//     不持锁回放是为了停世界：回放线程会在包边界安全点停驻，若此时持着提交锁，正在 pthread_mutex_lock 上排队的游戏线程进不了安全点、
//     不确认，停世界到期 abort（真机 11-29 第二局）。
//   · aq_run_after：队列不空就把这件事作为一项入队（排在已入队的提交后面，按入队顺序做，回放线程不持提交锁做）；队列空就当场做。给 FenceSync / 取图的
//     「按最近一次提交的栅栏发布」和上屏用：值要等那次提交回放出来才有。
//   · aq_drain_if_deferred(b)：b 还挂在队列里（某件事的参数是它）时，只等到挂它的最后那一项做完（水位），不等后面排着的提交。
//     SyncWait / QueueWaitSync / 同步对象重新初始化 / 销毁前用。aq_drain：跑空整条队列。
//   · 上屏作为一项入队（aq_run_after，AQ_SITE_PRESENT）。入队上屏时，上一次上屏那项还没做完就先等它做完：回放最多落后游戏一帧。
//     aq_run_present 返回这一项的序号（当场做了返回 0）。取图按「要交出的那张图上一次上屏那项」的序号等（aq_wait_present_seq）：
//     那项之前回放完就不等——上屏是把窗口图合成到交换链图上的一次 GPU 拷贝，之后往这张图画的命令在回放队列和 GPU 队列里都排在那次拷贝后面；
//     不等最近一次上屏（它用的是另一张图）。旧做法每次取图都等到最近一次上屏，游戏在上屏后马上取图，等于每帧等回放把整帧做完，
//     游戏、回放、GPU 三级串行（12-15 实测每帧约 15 毫秒）。aq_drain_present 留给找不到序号的保守路径。
//   · 等待都按 1 毫秒一段，段间放开提交锁过一次安全点（aq_hook_wait_safepoint）：等的人常是正在图形调用里的游戏线程，
//     停世界要它确认；回放线程这时可能正因停世界停在 busy 里，等的人不确认就是三方互等（真机 11-29：停世界 2 秒到期 abort）。
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mono_wait.h"
#ifndef AQ_CAP
#define AQ_CAP 256
#endif
static pthread_cond_t g_aq_work = PTHREAD_COND_INITIALIZER, g_aq_done_cv = PTHREAD_COND_INITIALIZER;   // 都配 g_sub_mu
typedef struct { uint64_t seq; void *q; int n; uint64_t *h; void (*fn)(void *, void *); void *a, *b; int present; } aq_item;   // fn != NULL = 一件事，否则一次提交
static aq_item g_aq_ring[AQ_CAP];   // 持 g_sub_mu 读写；序号 s 的项在 g_aq_ring[s % AQ_CAP]
static uint64_t g_aq_enq, g_aq_done, g_aq_last_present;   // 持 g_sub_mu：最后入队的序号、最后做完的序号、最近一次入队的上屏项序号（0 = 没有）
// 取提交锁的唯一原语（三端同一口径，S2Arm #2495 xq_lock 同形）：先 trylock；拿不到就登记「宿主侧安全等待」再阻塞等锁空出来。
//   不变式是「谁都不许持着提交锁停驻」（回放线程只持锁做簿记、提交与事项都放锁做）；这里兜的是持锁者在 GPU 等待等不可控处拿锁太久时，
//   等锁的游戏线程既不在游戏代码上、也没登记安全等待，停世界等不到它、到期 abort（0100CD4012DCA000，4 次 × 2 秒）。
//   撤销登记（aq_hook_lock_wait_end）要过返回屏障、取回虚拟核：有停世界时在那里停驻、核被占时在那里等。所以先放锁再撤销、撤销后重新 trylock：
//   持着锁撤销 = 持着提交锁停驻，等跑空的人（aq_wait_upto_locked 段间醒来要重取这把锁、那一下没登记）回不了安全点，停世界 2 秒到期
//   （实机 6 局 3 局：取图等上屏的游戏线程卡在条件变量等待里重取锁，未停稳 1/53，重试第 2 次才过）。
static void aq_lock(void) {
#ifndef AQ_MUTANT_PLAIN_LOCK
    while (pthread_mutex_trylock(&g_sub_mu)) {
        aq_hook_lock_wait_begin();
        pthread_mutex_lock(&g_sub_mu);   // 登记着等锁空出来
#ifndef AQ_MUTANT_END_HOLDING
        pthread_mutex_unlock(&g_sub_mu);   // 不持锁撤销（可能停驻 / 等核），回头重新 trylock
        aq_hook_lock_wait_end();
#else
        aq_hook_lock_wait_end();   // 负对照：持着锁撤销
        return;
#endif
    }
#else
    pthread_mutex_lock(&g_sub_mu);
#endif
}
static pthread_once_t g_aq_once = PTHREAD_ONCE_INIT;
static _Atomic int g_aq_started;   // 0 = 没起，1 = 回放线程在
static _Atomic uint64_t g_aq_jobs, g_aq_drains, g_aq_drain_ns, g_aq_replay_ns, g_aq_replay_cpu_ns, g_aq_depth_max;
// 跑空等待按取锁点分账（读数看「谁在等回放」）
enum { AQ_SITE_OTHER, AQ_SITE_SUBMIT, AQ_SITE_PRESENT, AQ_SITE_FINISH, AQ_SITE_EVENT, AQ_SITE_XQ, AQ_SITE_SYNC, AQ_NSITE };
static const char *const g_aq_site_name[AQ_NSITE] = {"其它", "提交（队列满）", "上屏 / 取图", "Finish", "等事件", "跨队列 / 旁路段", "等栅栏"};
static _Atomic uint64_t g_aq_site_n[AQ_NSITE], g_aq_site_ns[AQ_NSITE];
// 回放线程此刻在干什么（读数：跑空等待超长时打出来，见 aq_wait_upto_locked）：0 空等新活、1 回放一次提交、2 做一件事（栅栏发布 / 上屏）；g_aq_state_seq = 正在做的那一项的序号
static _Atomic int g_aq_state; static _Atomic uint64_t g_aq_state_seq, g_aq_state_ns;
static _Atomic int g_aq_long_n;   // 超长跑空等待已报的行数（一局至多 AQ_LONG_MAX 行）
enum { AQ_LONG_MAX = 8 };
#define AQ_LONG_NS 2000000000ull   // 跑空等待超过这么久打一行
static void *aq_main(void *arg) {
    (void)arg;
    aq_hook_thread_start();
    uint64_t last = aq_hook_now_ns(), j0 = 0, d0 = 0, dn0 = 0, r0 = 0, rc0 = 0;
    aq_lock();
    for (;;) {
        atomic_store_explicit(&g_aq_state, 0, memory_order_relaxed); atomic_store_explicit(&g_aq_state_ns, aq_hook_now_ns(), memory_order_relaxed);
        while (g_aq_done == g_aq_enq) pthread_cond_wait(&g_aq_work, &g_sub_mu);
        aq_item *it = &g_aq_ring[(g_aq_done + 1) % AQ_CAP];
        atomic_store_explicit(&g_aq_state_seq, g_aq_done + 1, memory_order_relaxed); atomic_store_explicit(&g_aq_state_ns, aq_hook_now_ns(), memory_order_relaxed);
        atomic_store_explicit(&g_aq_state, it->fn ? 2 : 1, memory_order_relaxed);
        if (it->fn) {   // 一件事（栅栏发布、上屏）：同提交一样不持提交锁做、busy / idle 包住——它可能放行停住的跨队列工作、在包边界安全点停驻，
            //   持着锁停驻时取锁的游戏线程卡在 pthread_mutex_lock 上进不了安全点，停世界到期 abort（12-03 真机 f2c-archaq1：取图等上屏这一项）。
            //   不持锁也不会与持锁者并发碰回放核心：这一项没做完（g_aq_done 没推过它），跑空的人都在等；提交点只入队
            void (*fn)(void *, void *) = it->fn; void *a = it->a, *b = it->b;
#ifndef AQ_MUTANT_FN_HOLD_LOCK
            pthread_mutex_unlock(&g_sub_mu);
#endif
            aq_hook_busy(); fn(a, b); aq_hook_idle();
#ifndef AQ_MUTANT_FN_HOLD_LOCK
            aq_lock();
#endif
        } else {
            void *q = it->q; int n = it->n; uint64_t *h = it->h;
#ifndef AQ_MUTANT_HOLD_LOCK
            pthread_mutex_unlock(&g_sub_mu);
#endif
            aq_hook_busy();
            uint64_t t0 = aq_hook_now_ns(), c0 = aq_hook_cpu_ns();
            aq_hook_replay(q, h, n);   // 不持提交锁（见上）；这一项没做完，跑空者都在等
            atomic_fetch_add(&g_aq_replay_ns, aq_hook_now_ns() - t0); atomic_fetch_add(&g_aq_replay_cpu_ns, aq_hook_cpu_ns() - c0);
            aq_hook_idle();
            free(h);
#ifndef AQ_MUTANT_HOLD_LOCK
            aq_lock();
#endif
        }
        int was_submit = !it->fn;
        it->h = NULL; it->fn = NULL; it->a = it->b = NULL;
        g_aq_done++;
        pthread_cond_broadcast(&g_aq_done_cv);
        if (was_submit) aq_hook_left();
        uint64_t now = aq_hook_now_ns();
        if (now - last >= 5000000000ull) {
            uint64_t j = atomic_load(&g_aq_jobs), d = atomic_load(&g_aq_drains), dn = atomic_load(&g_aq_drain_ns), r = atomic_load(&g_aq_replay_ns), rc = atomic_load(&g_aq_replay_cpu_ns);
            double sec = (double)(now - last) / 1e9;
            AQ_LOG("异步回放（近 %.1f 秒）：入队 %llu 项、队列最深 %llu 项；跑空等待 %llu 次共 %.1f 毫秒；回放线程回放墙钟 %.1f 毫秒、CPU %.1f 毫秒（每秒）",
                   sec, (unsigned long long)(j - j0), (unsigned long long)atomic_exchange(&g_aq_depth_max, 0), (unsigned long long)(d - d0), (double)(dn - dn0) / 1e6,
                   (double)(r - r0) / 1e6 / sec, (double)(rc - rc0) / 1e6 / sec);
            {   // 按取锁点：次数 / 毫秒（只列有等的）
                static uint64_t sn0[AQ_NSITE], sns0[AQ_NSITE]; char b[400]; size_t o = 0; b[0] = 0;
                for (int k = 0; k < AQ_NSITE; k++) {
                    uint64_t sn = atomic_load(&g_aq_site_n[k]), sns = atomic_load(&g_aq_site_ns[k]);
                    if (sn != sn0[k] && o < sizeof b) o += (size_t)snprintf(b + o, sizeof b - o, "%s%s %llu 次 %.1f 毫秒", o ? "、" : "", g_aq_site_name[k], (unsigned long long)(sn - sn0[k]), (double)(sns - sns0[k]) / 1e6);
                    sn0[k] = sn; sns0[k] = sns;
                }
                if (o) AQ_LOG("异步回放跑空等待按取锁点（近 %.1f 秒）：%s", sec, b);
            }
            last = now; j0 = j; d0 = d; dn0 = dn; r0 = r; rc0 = rc;
        }
    }
    return NULL;
}
static void aq_start(void) {
    pthread_t t; int e = pthread_create(&t, NULL, aq_main, NULL);
    if (e) { AQ_LOG("【红】异步回放：建回放线程失败（%d），没有回放就画不出东西，停止", e); abort(); }   // 只有这一种回放方式，不退回同步
    pthread_detach(t); atomic_store(&g_aq_started, 1);
}
static void aq_on(void) { if (!atomic_load(&g_aq_started)) pthread_once(&g_aq_once, aq_start); }   // 第一次提交时起回放线程
// 持 g_sub_mu 调：等到序号 upto 那一项做完（等的间隙放锁过安全点）；site 只用于读数分账
static void aq_wait_upto_locked(uint64_t upto, int site) {
    if (g_aq_done >= upto) return;
    uint64_t t0 = aq_hook_now_ns(), sp_ns = 0; int told = 0;
    while (g_aq_done < upto) {
        mono_cond_wait_until(&g_aq_done_cv, &g_sub_mu, mono_now_ns() + 1000000);   // 1 毫秒一段，按单调钟（墙钟校时不改段长）
#ifndef AQ_MUTANT_NO_SAFEPOINT
        if (g_aq_done < upto) { uint64_t s0 = aq_hook_now_ns(); pthread_mutex_unlock(&g_sub_mu); aq_hook_wait_safepoint(); aq_lock(); sp_ns += aq_hook_now_ns() - s0; }
#endif
        // 读数（实机停帧：取图等上屏 10 秒，同一刻回放线程却在空等新活，定不了是谁没往前走）：等满 AQ_LONG_NS 打一行队列与回放线程的现状，一局至多 AQ_LONG_MAX 行
        if (!told && g_aq_done < upto && aq_hook_now_ns() - t0 >= AQ_LONG_NS && atomic_fetch_add(&g_aq_long_n, 1) < AQ_LONG_MAX) {
            told = 1;
            static const char *const st[] = {"空等新活", "回放一次提交", "做一件事（栅栏发布 / 上屏）"};
            const int k = atomic_load_explicit(&g_aq_state, memory_order_relaxed);
            AQ_LOG("【红】异步回放：%s 跑空等待已 %.1f 秒（其中过安全点 %.1f 秒）：等到序号 %llu，已做 %llu、已入队 %llu、最近一次上屏项 %llu；回放线程%s（序号 %llu，已 %.1f 秒）",
                   site >= 0 && site < AQ_NSITE ? g_aq_site_name[site] : "?", (double)(aq_hook_now_ns() - t0) / 1e9, (double)sp_ns / 1e9,
                   (unsigned long long)upto, (unsigned long long)g_aq_done, (unsigned long long)g_aq_enq, (unsigned long long)g_aq_last_present,
                   st[k >= 0 && k < 3 ? k : 0], (unsigned long long)atomic_load_explicit(&g_aq_state_seq, memory_order_relaxed),
                   (double)(aq_hook_now_ns() - atomic_load_explicit(&g_aq_state_ns, memory_order_relaxed)) / 1e9);
        }
    }
    uint64_t dt = aq_hook_now_ns() - t0; atomic_fetch_add(&g_aq_drains, 1); atomic_fetch_add(&g_aq_drain_ns, dt);
    if (told) AQ_LOG("异步回放：上一行那次跑空等待结束，共 %.1f 秒（其中过安全点 %.1f 秒）", (double)dt / 1e9, (double)sp_ns / 1e9);
    if (site >= 0 && site < AQ_NSITE) { atomic_fetch_add(&g_aq_site_n[site], 1); atomic_fetch_add(&g_aq_site_ns[site], dt); }
}
// 队列满：等出一个空位。等的间隙放过锁，别的入队者可能先占了空出的那一格，所以回来要重查（issue #354：只等一次会多压一项、
//   越过容量覆盖回放线程正在做的那一格，转一圈后被当成 q=NULL 的提交回放）
static void aq_wait_room_locked(int site) {
#ifndef AQ_MUTANT_ROOM_ONCE
    while (g_aq_enq - g_aq_done >= AQ_CAP) aq_wait_upto_locked(g_aq_enq - AQ_CAP + 1, site);
#else
    if (g_aq_enq - g_aq_done >= AQ_CAP) aq_wait_upto_locked(g_aq_enq - AQ_CAP + 1, site);
#endif
}
static void aq_wait_drained_locked(int site) {   // 持 g_sub_mu 调：跑空整条队列。等的间隙放过锁，提交点可能又入了项：循环到返回时真空（持锁者不与回放并发）；
#ifndef AQ_MUTANT_NO_DRAIN                       //   提交线程最多领先一帧（aq_run_present），所以这个循环有界
    while (g_aq_done != g_aq_enq) aq_wait_upto_locked(g_aq_enq, site);
#else
    aq_wait_room_locked(site);   // 负对照只去掉跑空，入队仍要有空位
#endif
}
// 取提交锁（回放线程本身不经这里取锁）。提交点只要有空位；其余点跑空
static void sub_lock_at(int site) {
    aq_lock();
#ifndef AQ_MUTANT_SUBMIT_DRAIN
    if (site == AQ_SITE_SUBMIT) { aq_wait_room_locked(site); return; }
#endif
    aq_wait_drained_locked(site);
}
static void sub_lock(void) __attribute__((unused));   // 单测（t_nvn_aq.c）用；生产各点都带取用点名走 sub_lock_at
static void sub_lock(void) { sub_lock_at(AQ_SITE_OTHER); }
static void aq_push_locked(const aq_item *it) {   // 持锁、已有空位：入队一项、叫醒回放线程
    if (g_aq_enq - g_aq_done >= AQ_CAP) {   // 不变式：排着的不超过容量（越过就会覆盖还没做完的那一项）。宁可停下报红，不悄悄写坏
        AQ_LOG("【红】异步回放：入队时队列已满（排着 %llu 项，容量 %d），会覆盖还没回放的项，停止", (unsigned long long)(g_aq_enq - g_aq_done), AQ_CAP);
        abort();
    }
    uint64_t s = ++g_aq_enq; aq_item *d = &g_aq_ring[s % AQ_CAP]; *d = *it; d->seq = s;
    if (it->present) g_aq_last_present = s;
    uint64_t depth = g_aq_enq - g_aq_done, m = atomic_load(&g_aq_depth_max); while (depth > m && !atomic_compare_exchange_weak(&g_aq_depth_max, &m, depth)) {}
    atomic_fetch_add(&g_aq_jobs, 1);
    pthread_cond_signal(&g_aq_work);
}
static void aq_run_after(void (*fn)(void *, void *), void *a, void *b, int site) {
    aq_lock();
#ifndef AQ_MUTANT_DEFER_NOW
    if (g_aq_done != g_aq_enq) {
        aq_wait_room_locked(site);
        aq_item it = {0}; it.fn = fn; it.a = a; it.b = b;
        aq_push_locked(&it);
        pthread_mutex_unlock(&g_sub_mu); return;
    }
#else
    (void)site;
    aq_wait_drained_locked(site);
#endif
    fn(a, b);
    pthread_mutex_unlock(&g_sub_mu);
}
// 必须在回放线程上做的事：总是作为一项入队，排在已入队的提交之后；aq_call 等它做完再返回（要它的结果，例如 Finish 要的栅栏）。
static void aq_call(void (*fn)(void *, void *), void *a, void *b, int site) {
    aq_on();
    aq_lock();
    aq_wait_room_locked(site);
    aq_item it = {0}; it.fn = fn; it.a = a; it.b = b;
    aq_push_locked(&it);
#ifndef AQ_MUTANT_CALL_NO_WAIT
    aq_wait_upto_locked(g_aq_enq, site);
#endif
    pthread_mutex_unlock(&g_sub_mu);
}
// 上屏：作为一项入队；上一次上屏那项还没做完就先等它（回放最多落后游戏一帧）。返回这一项的序号，当场做了返回 0
static uint64_t aq_run_present(void (*fn)(void *, void *), void *a) {
    aq_lock();
#ifndef AQ_MUTANT_NO_FRAME_BOUND
    aq_wait_upto_locked(g_aq_last_present, AQ_SITE_PRESENT);
#endif
    if (g_aq_done != g_aq_enq) {
        aq_wait_room_locked(AQ_SITE_PRESENT);
        aq_item it = {0}; it.fn = fn; it.a = a; it.present = 1;
        aq_push_locked(&it);
        const uint64_t seq = g_aq_enq;
        pthread_mutex_unlock(&g_sub_mu); return seq;
    }
    fn(a, NULL);
    pthread_mutex_unlock(&g_sub_mu);
    return 0;
}
// 取图：只等到序号 seq 那项（要交出的那张图上一次上屏那项）做完；0 = 那次上屏当场做过，不等。
//   负对照 AQ_MUTANT_ACQ_LAST_PRESENT（照旧等到最近一次上屏）、AQ_MUTANT_ACQ_SEQ_SKIP（一律不等）
static void aq_wait_present_seq(uint64_t seq) {
#if defined(AQ_MUTANT_ACQ_LAST_PRESENT)
    (void)seq; aq_lock(); aq_wait_upto_locked(g_aq_last_present, AQ_SITE_PRESENT); pthread_mutex_unlock(&g_sub_mu);
#elif defined(AQ_MUTANT_ACQ_SEQ_SKIP)
    (void)seq;
#else
    if (!seq) return;
    aq_lock();
    aq_wait_upto_locked(seq, AQ_SITE_PRESENT);
    pthread_mutex_unlock(&g_sub_mu);
#endif
}
static void aq_drain_present(void) {   // 取图：只等到最近一次上屏那项做完（它后面已入队的下一帧提交不等）
    aq_lock();
#ifndef AQ_MUTANT_ACQ_FULL_DRAIN
    aq_wait_upto_locked(g_aq_last_present, AQ_SITE_PRESENT);
#else
    aq_wait_drained_locked(AQ_SITE_PRESENT);
#endif
    pthread_mutex_unlock(&g_sub_mu);
}
static void aq_drain_if_deferred(void *b) {   // 这个对象挂在队列里时只等到挂它的最后那一项（同步对象等待 / 重新初始化 / 销毁前用）
    aq_lock();
    uint64_t upto = 0;
    for (uint64_t s = g_aq_done + 1; s <= g_aq_enq; s++) { const aq_item *it = &g_aq_ring[s % AQ_CAP]; if (it->fn && (it->a == b || it->b == b)) upto = s; }
    if (upto) aq_wait_upto_locked(upto, AQ_SITE_SYNC);
    pthread_mutex_unlock(&g_sub_mu);
}
static void aq_drain(void) { sub_lock_at(AQ_SITE_SYNC); pthread_mutex_unlock(&g_sub_mu); }
// 首遇推演（回放核心 rp_draw.c rp_peek.inc，经 hle_nvn.c nvn_aq_peek）看排在后面的提交：正在回放的那一项（g_aq_done + 1）之后、
//   已入队的各次提交的命令列表句柄，按入队顺序摊平拷出（每次提交前放一个 0 作分隔：通道不跨提交），最多 cap 个，返回个数。只读队列，不动任何一项；
//   只 trylock：提交锁正被别人持着就不看（返回 0），回放线程不在这里等任何人。在回放线程上调（它之后的项还没回放，句柄数组不会被放掉）
static int aq_peek(uint64_t *out, int cap) {
    if (pthread_mutex_trylock(&g_sub_mu)) return 0;
    int n = 0;
    for (uint64_t s = g_aq_done + 2; s <= g_aq_enq && n < cap; s++) {
        const aq_item *it = &g_aq_ring[s % AQ_CAP];
        if (it->fn || !it->h) continue;
        out[n++] = 0;
        for (int i = 0; i < it->n && n < cap; i++) out[n++] = it->h[i];
    }
    pthread_mutex_unlock(&g_sub_mu);
    return n;
}
// 持提交锁（经 sub_lock_at(AQ_SITE_SUBMIT) 取的，已有空位）调：入队一次提交。回 1 = 已入队（在途调用交给回放线程）；
//   0 = 句柄数组拷贝分配不到（内存耗尽的出错处理）：调用方先跑空，再在本线程按序回放这一次
static int aq_enqueue(void *q, const uint64_t *h, int n) {
    uint64_t *hc = malloc((size_t)(n > 0 ? n : 1) * sizeof *hc);
    if (!hc) return 0;
    if (n > 0) memcpy(hc, h, (size_t)n * sizeof *hc);
    aq_item it = {0}; it.q = q; it.n = n; it.h = hc;
    aq_push_locked(&it);
    return 1;
}
