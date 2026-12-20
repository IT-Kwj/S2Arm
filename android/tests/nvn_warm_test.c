// nvn_warm.c（预热调度）的宿主回归：用可控的假 owner 证明时序合同，不碰 GPU、不碰真清单。
// 覆盖：
//   1) 顺序：程序清单全部走完（含在途重试）之后才开始管线清单；
//   2) 在途重试：build 返回 1 的条目会被重试，最终成功计入 built，不丢；
//   3) 计数：失败条目计入 failed，不阻塞其它条目；
//   4) Stop（快落盘）：返回 0、任务线程退出、两个 owner 的清单都落盘、后台静默被调用、耗时远小于统一截止；
//   5) Stop（慢落盘 3 秒）：**返回 1、记「未完成」、耗时远小于这次落盘**——落盘归预热线程（或一次性 saver），
//      Stop 调用线程绝不做文件 IO；到点后后台继续把清单写完（旧文件在此之前保留）；
//   6) 没有预热线程时（开关关闭 / 线程起不来 / 本局从未 start）由一次性 saver 落盘，Stop 同样有界；
//   7) 开关：debug.s2a.nvk_warm=0 时不起线程；
//   8) 宿主读的进度 s2a_warm_progress（与 iOS 同口径）：phase / total / done / rate / pending_first 随闸放行逐段核对；
//   9) 读进度与预热并发（配 TSan 跑）。
// 各场景各跑一个进程：平台开关在进程内不变（nvn_plat.h 契约），且 Stop 之后本模块不再起线程（g_retired）。
//   NVK_WARM_OFF=1                     → 场景 7（+ 6 的快落盘）
//   NVK_WARM_SLOW_SAVE_US=<微秒>       → 场景 5
//   NVK_WARM_OFF=1 NVK_WARM_SLOW_SAVE_US=<微秒> → 场景 6（没有预热线程 + 慢落盘）
//   NVK_TEST_PROGRESS=1                → 场景 8
//   NVK_TEST_PROGRESS_RACE=1           → 场景 9
// 合同参考 graphics/nvn/gfx/nvn/nvn_mtl.m 的 warm_start（后台清单预热、不挡首帧）与 nvn_warm.h 的 Stop 合同。
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nvn_diag.h"
#include "nvn_vk_driver_cache.h"
#include "../../android/native/nvn/nvn_warm.h"
#include "../../android/native/nvn/nvn_vk_prog_warm.h"
#include "../../android/native/nvn/nvn_vk_gfx_warm.h"
#include "../../android/native/nvn/nvn_vk_pipe_warm.h"
#include "../../graphics/nvn/gfx/nvn/nvn_warm.h"   // s2a_warm_progress / s2a_warm_state（两端同一份）

// ---- 假 owner（被 nvn_warm.c 调用的两个模块）----
// debug.s2a.nvk_warm 的假替身。平台开关在进程内不变（nvn_plat.h 契约），所以「关」与「开」用两次进程跑：
// 本程序第二次带 NVK_WARM_OFF=1 起，断言起不来线程。
static int g_flag = 1;
static int g_prog_total = 6, g_pipe_total = 4;
// 假时钟只在调度器走到空闲等待时推进。两个槽先后到期，第二槽先发布。
static atomic_int retry_ms, retry_ok;
static int retry_mode, retry_count[2], retry_at[2], retry_first = -1;
int64_t retry_clock_ms(void) { return 1000 + atomic_load(&retry_ms); }
void retry_sleep(unsigned ms) { atomic_fetch_add(&retry_ms, (int)ms); }
static int delayed_publish(int i) {
    assert(i == 0 || i == 1);
    const int now = atomic_load(&retry_ms);
    assert((!retry_count[i] || now > retry_at[i]) && "unpublished retry spun without waiting");
    retry_at[i] = now;
    assert(++retry_count[i] <= (retry_mode == 2 ? 260 : 12) && "no retry backoff");
    if ((!i && retry_mode == 2) || now < (i ? 5 : 200)) return 1;
    if (retry_first < 0) retry_first = i;
    atomic_fetch_add(&retry_ok, 1);
    return 0;
}
static int g_prog_taken, g_pipe_taken;
static atomic_int g_order_violation;    // 管线先于程序被取走 = 1
static atomic_int g_retry_prog = 2;     // 前 2 次调用返回 1（在途），之后成功
static atomic_int g_prog_built, g_prog_failed, g_pipe_built, g_pipe_failed;
static atomic_int g_saved, g_quiesced;

// 落盘慢桩：NVK_WARM_SLOW_SAVE_US 设置程序清单的假 IO 时长（复核用 900 毫秒：远大于 Stop 的 500 毫秒截止）。
static atomic_int g_save_delay_us;
// 慢落盘场景的假 IO 时长：取 3 秒，远大于 Stop 的 500 毫秒截止。判「Stop 有没有等落盘」看 Stop 的决定（返回 1、记「未完成」）
//   与耗时是否远小于这次落盘，不卡墙钟毫秒：门禁机负载高时调度抖动不是我方输出（11-18 一次 964 毫秒误红，平时 500–510）。
#define SLOW_SAVE_US 3000000
// Stop 的读数行与红行：落盘归属改到后台之后，「Stop 有没有超时」只能从这一行看出来，所以断言它。
static char g_stop_line[512];
static atomic_int g_stop_lines;   // 「停局：耗时」读数行出现的次数：幂等的第二次 Stop 不许再走一遍收尾
static atomic_int g_red_seen;
uint32_t g_nvn_diag;
static atomic_int g_periodic_lane_logs, g_periodic_save_logs;
static atomic_int g_periodic_prog_calls, g_periodic_pipe_calls;
// 桩：后端驱动管线缓存（nvn_gpu_vk_pipe_cache_status / kick）。created = 本局经缓存建出条数，committed = 已写出的代际；
//   kick 起一次写出即把 committed 推到 created（写盘线程完成），记次数与第一次的时刻；busy = 1 时报「正在写」。
static _Atomic uint64_t g_plc_created, g_plc_committed;
static atomic_int g_plc_kicks, g_plc_busy;
static _Atomic int64_t g_plc_first_kick_ms;
int nvn_gpu_vk_pipe_cache_status(struct nvk_driver_cache_status *out, int measure) {
    (void)measure; memset(out, 0, sizeof *out);
    out->created = atomic_load(&g_plc_created); out->committed = atomic_load(&g_plc_committed);
    out->persistent = 1; out->saving = atomic_load(&g_plc_busy);
    return 1;
}
int nvn_gpu_vk_pipe_cache_kick(void) {
    if (atomic_load(&g_plc_created) <= atomic_load(&g_plc_committed)) return 0;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t zero = 0; atomic_compare_exchange_strong(&g_plc_first_kick_ms, &zero, (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
    atomic_fetch_add(&g_plc_kicks, 1);
    atomic_store(&g_plc_committed, atomic_load(&g_plc_created));
    return 1;
}
static atomic_int g_burst_logs, g_burst_flag = 1;   // NVK_TEST_BURST：成批新配方提前落盘的日志行数 / 开关 nvk_warm_burst_save
static _Atomic uint64_t g_pipe_recorded;            // 桩 nvk_pipe_warm_stats.recorded（本局新收管线配方累计）
static _Atomic uint64_t g_prog_changed, g_prog_touch; // 桩 nvk_prog_warm_stats.changed（载荷变更）/ 额外的 recorded（只碰热度的使用）
static _Atomic int64_t g_burst_first_ms;            // 第一行「成批新配方提前落盘」的单调钟毫秒（0 = 没有）
static atomic_int g_draw_save_logs;                 // 「绘制路径新建后清单提前落盘」行数
static _Atomic int64_t g_draw_save_first_ms;        // 其第一行的单调钟毫秒
static atomic_int g_creation_feedback_reported, g_cache_lane_reported;
static atomic_int g_alias_published[256];
static atomic_int g_pipe_rc1_count;
static atomic_int g_alias_first_flag = -1;
static char g_progress_line[1536];
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
// 场景 8 的闸：每次 build 先拿一张票，-1 = 不闸。测试按批发票，done 只能走到发出去的票数
static atomic_int g_tokens = -1;
static void take_token(void) {
    for (;;) {
        int t = atomic_load(&g_tokens);
        if (t < 0) return;
        if (t > 0 && atomic_compare_exchange_weak(&g_tokens, &t, t - 1)) return;
        usleep(1000);
    }
}
// 首遇队列（nvn_vk_pipe_demand.c）的替身：pending_first 原样转给宿主
static _Atomic long g_fake_first_pend;
long nvn_vk_pipe_demand_pending(void) { return atomic_load(&g_fake_first_pend); }

static _Atomic uint64_t g_plc_draw;   // 桩：绘制路径新建累计（warm_tick_plc 的判据输入）
enum nvk_pipe_feedback_mode nvn_vk_pipe_creation_stats(struct nvk_pipe_creation_stats out[NVK_PIPE_CREATION_BUCKETS]) {
    memset(out, 0, sizeof(*out) * NVK_PIPE_CREATION_BUCKETS);
    out[NVK_PIPE_GFX_WARM] = (struct nvk_pipe_creation_stats){.created = 2, .valid = 1, .no_feedback = 1,
                                                          .app_hit = 1, .driver_ns = 100, .driver_p95_le_ns = 103,
                                                          .wall_ns = 200};
    out[NVK_PIPE_COMPUTE_DRAW].created = atomic_load(&g_plc_draw);   // NVK_TEST_BURST=plc*：绘制路径新建（桩）
    return NVK_PIPE_FEEDBACK_ON;
}

uint64_t nvk_shader_live_translations(void) { return 3; }
void nvn_vk_lane_counts(struct nvk_lane_counts *out) {
    *out = (struct nvk_lane_counts){.warm_draw_hit=9, .warm_draw_miss=4};
}

int nvn_plat_flag(const char *name, int dflt) {
    if (!strcmp(name, "nvk_warm")) return g_flag;
    if (!strcmp(name, "nvk_warm_burst_save")) return atomic_load(&g_burst_flag);
    if (!strcmp(name, "nvk_warm_alias_first")) {
        int ov = atomic_load(&g_alias_first_flag);
        return ov >= 0 ? ov : dflt;
    }
    return dflt;
}
void nvn_plat_log(int level, const char *cls, const char *text) {
    (void)cls;
    if (level == 2) atomic_store(&g_red_seen, 1);   // NVN_PLAT_LOG_RED = 2（graphics/nvn/replay/nvn_plat.h）
    if (text && strstr(text, "nvk warm 收尾:") &&
        strstr(text, "PSO feedback=on") && strstr(text, "gfx_warm=2/1/1/1/100/103/200") &&
        strstr(text, "compute_draw=0/0/0/0/0/0/0"))
        atomic_store(&g_creation_feedback_reported, 1);
    if (text && strstr(text, "nvk warm 定期落盘"))
        atomic_fetch_add(&g_periodic_save_logs, 1);
    if (text && strstr(text, "nvk warm 成批新配方提前落盘")) {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        int64_t zero = 0; atomic_compare_exchange_strong(&g_burst_first_ms, &zero, (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
        atomic_fetch_add(&g_burst_logs, 1);
    }
    if (text && strstr(text, "nvk warm 绘制路径新建后清单提前落盘")) {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        int64_t zero = 0; atomic_compare_exchange_strong(&g_draw_save_first_ms, &zero, (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
        atomic_fetch_add(&g_draw_save_logs, 1);
    }
    if (text && strstr(text, "nvk cache_lane phase=periodic"))
        atomic_fetch_add(&g_periodic_lane_logs, 1);
    if (text && strstr(text, "nvk cache_lane phase=final complete=1") &&
        strstr(text, "save_ok=2 saved_bytes=808 saved_entries=2") &&
        strstr(text, "warm_draw_hit=9 warm_draw_miss=4") && strstr(text, "live_shader_translate=3"))
        atomic_store(&g_cache_lane_reported, 1);
    if (text && (strstr(text, "nvk warm 清单完成:") || strstr(text, "nvk warm 收尾:"))) {
        pthread_mutex_lock(&g_log_mu);
        snprintf(g_progress_line, sizeof g_progress_line, "%s", text);
        pthread_mutex_unlock(&g_log_mu);
    }
    if (text && strstr(text, "停局：耗时")) { snprintf(g_stop_line, sizeof g_stop_line, "%s", text); atomic_fetch_add(&g_stop_lines, 1); }
}
static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static struct nvk_gfx_warm_plan {
    int (*stopping)(void *);
    void *user;
} g_gfx_plan;
static int g_gfx_test, g_gfx_stop;
static atomic_int g_gfx_begun, g_gfx_built, g_gfx_finished, g_gfx_persisted, g_gfx_ended, g_prog_loaded;

static void warm_list_done_check(void);
int nvk_gfx_warm_begin(struct nvk_gfx_warm_plan **out, int (*stopping)(void *), void *user) {
    *out = NULL;
    if (!g_gfx_test) return 0;
    assert(atomic_load(&g_prog_loaded) > 0);   // 配方预热排在清单载入之后（之前不能定期落盘，先写会盖掉上一局清单）
    warm_list_done_check();   // 上一局清单（程序、管线）全部取完才轮到整包配方
    g_gfx_plan = (struct nvk_gfx_warm_plan){stopping, user};
    *out = &g_gfx_plan;
    return 2;
}
void nvk_gfx_warm_build(struct nvk_gfx_warm_plan *plan, size_t index) {
    assert(plan == &g_gfx_plan && index == (size_t)atomic_load(&g_gfx_built));
    atomic_fetch_add(&g_gfx_begun, 1);
    if (g_gfx_stop)
        while (!plan->stopping(plan->user)) usleep(1000);
    atomic_fetch_add(&g_gfx_built, 1);
}
void nvk_gfx_warm_finished(struct nvk_gfx_warm_plan *plan) {
    assert(plan == &g_gfx_plan && atomic_load(&g_gfx_built) == 2);
    atomic_fetch_add(&g_gfx_finished, 1);
}
void nvk_gfx_warm_persist(struct nvk_gfx_warm_plan *plan) {
    if (!plan) return;
    assert(plan == &g_gfx_plan && atomic_load(&g_gfx_finished) == 1);
    atomic_fetch_add(&g_gfx_persisted, 1);
}
// 并行预热池替身（nvk_gpl_warm_canon / _poll / _stop）：一条线程按序号建，停局在两份之间看。合同：计划要等池停了（线程收齐）才释放
static atomic_int g_pool_live, g_pool_done, g_pool_exited, g_pool_fail;
static pthread_t g_pool_th;
static size_t g_pool_count;
static void *pool_main(void *unused) {
    (void)unused;
    for (size_t i = 0; i < g_pool_count && !g_gfx_plan.stopping(g_gfx_plan.user); i++) {
        nvk_gfx_warm_build(&g_gfx_plan, i);
        atomic_fetch_add(&g_pool_done, 1);
    }
    atomic_store(&g_pool_exited, 1);
    return NULL;
}
int nvk_gpl_warm_canon(struct nvk_gfx_warm_plan *plan, size_t count, int (*stopping)(void *), void *user) {
    assert(plan == &g_gfx_plan && count == 2 && stopping && !user && !atomic_load(&g_pool_live));
    if (atomic_load(&g_pool_fail)) return 0;
    g_pool_count = count;
    atomic_store(&g_pool_live, 1);
    assert(!pthread_create(&g_pool_th, NULL, pool_main, NULL));
    return 1;
}
int nvk_gpl_warm_canon_poll(size_t *done) {
    if (!atomic_load(&g_pool_live)) return -1;
    *done = (size_t)atomic_load(&g_pool_done);
    return atomic_load(&g_pool_exited);
}
static atomic_int hints_closed;
void nvk_gfx_hints_open(void) { atomic_store(&hints_closed, 0); }
void nvk_gfx_hints_close(void) { atomic_store(&hints_closed, 1); }
void nvk_gfx_hints_release(void) { assert(!atomic_load(&g_pool_live)); nvk_gfx_hints_close(); }
void nvk_gfx_warm_end(struct nvk_gfx_warm_plan *plan) {
    if (!plan) return;
    assert(plan == &g_gfx_plan);
    assert(!atomic_load(&g_pool_live));   // 池还在建就释放计划 = 释放后使用
    atomic_fetch_add(&g_gfx_ended, 1);
}

static int g_gpl_warm_test;
static atomic_int g_gpl_warm_started, g_gpl_warm_sealed, g_gpl_warm_persisted, g_gpl_warm_stopped;
static atomic_int g_gpl_warm_seal_order_err;

int nvn_gpu_vk_gpl_warm_supported(void) { return g_gpl_warm_test ? 1 : 0; }
int nvn_gpu_vk_gpl_pre_seen(int *out_clip_neg1) { if (out_clip_neg1) *out_clip_neg1 = 0; return 0; }
int nvk_gpl_warm_start(int have_programs, int (*stopping)(void *), void *user) {
    (void)stopping; (void)user;
    if (!g_gpl_warm_test) return 0;
    assert(have_programs && atomic_load(&g_prog_loaded) > 0);
    atomic_fetch_add(&g_gpl_warm_started, 1);
    return 1;
}
void nvk_gpl_warm_seal(void) {
    if (g_prog_taken < g_prog_total || g_pipe_taken > 0) atomic_store(&g_gpl_warm_seal_order_err, 1);
    atomic_fetch_add(&g_gpl_warm_sealed, 1);
}
void nvk_gpl_warm_persist(void) {
    atomic_fetch_add(&g_gpl_warm_persisted, 1);
}
void nvk_gpl_warm_stop(void) {
    atomic_fetch_add(&g_gpl_warm_stopped, 1);
    if (atomic_load(&g_pool_live)) {
        pthread_join(g_pool_th, NULL);
        atomic_store(&g_pool_live, 0);
    }
}
int nvk_prog_warm_load(void) {
    if (g_gfx_test) assert(atomic_load(&g_gfx_begun) == 0);
    atomic_fetch_add(&g_prog_loaded, 1);
    return g_prog_total;
}
int nvk_prog_warm_pending(void) { return g_prog_total - g_prog_taken; }
static atomic_int g_take_gate;   // 1 = 取程序前先等（冻结用例：等用例在冻结后追加完新身份再放行，取走一定发生在追加之后）
int nvk_prog_warm_take(struct nvk_prog_rec *out) {
    for (int i = 0; i < 10000 && atomic_load(&g_take_gate); i++) usleep(1000);
    if (g_prog_taken >= g_prog_total) return 0;
    memset(out, 0, sizeof *out);
    out->identity[0] = (uint8_t)g_prog_taken++;
    out->stage_mask = 3;
    return 1;
}
// 同内容组的变体程序（清单 rec.alias）替身：顺序用例里开 3 条（身份首字节 0xA0 + i）。合同：代表程序与全部管线都取完之后才取；
//   建法照程序（nvk_prog_warm_build），一次成功、不重试。g_*_frozen = 开局冻结的条数（用例中途会追加新身份）。
static int g_alias_total, g_alias_taken, g_prog_frozen, g_pipe_frozen;
static atomic_int g_alias_order_violation, g_alias_builds;
int nvk_prog_warm_alias_pending(void) { return g_alias_total - g_alias_taken; }
int nvk_prog_warm_take_alias(struct nvk_prog_rec *out) {
    if (g_alias_taken >= g_alias_total) return 0;
    const int af_on = atomic_load(&g_alias_first_flag) != 0;
    if (af_on) {
        if (g_prog_taken < g_prog_frozen || g_pipe_taken > 0) atomic_store(&g_alias_order_violation, 1);
    } else {
        if (g_prog_taken < g_prog_frozen || g_pipe_taken < g_pipe_frozen) atomic_store(&g_alias_order_violation, 1);
    }
    memset(out, 0, sizeof *out);
    out->identity[0] = (uint8_t)(0xA0 + g_alias_taken++);
    out->stage_mask = 3; out->alias = 1;
    return 1;
}
static atomic_int g_prog_attempts[64];
int nvk_prog_warm_build(const struct nvk_prog_rec *rec) {
    if (retry_mode) return delayed_publish(rec->identity[0]);
    take_token();
    if (rec->alias) {
        atomic_store(&g_alias_published[rec->identity[0]], 1);
        atomic_fetch_add(&g_alias_builds, 1);
        return 0;
    }
    int id = rec->identity[0];
    int n = atomic_fetch_add(&g_prog_attempts[id], 1);
    if (getenv("NVK_TEST_ALIAS_FIRST")) {
        atomic_store(&g_alias_published[id], 1);
        atomic_fetch_add(&g_prog_built, 1);
        return 0;
    }
    if (id == 3) return -1;                                  // 一条固定失败
    if (n < atomic_load(&g_retry_prog)) return 1;            // 前几条在途：应被重试
    atomic_store(&g_alias_published[id], 1);
    atomic_fetch_add(&g_prog_built, 1);
    return 0;
}
void nvk_prog_warm_note(const struct nvk_prog_rec *rec) { (void)rec; }
void nvk_prog_warm_save(void) {
    int d = atomic_load(&g_save_delay_us);
    if (d > 0) usleep((useconds_t)d);
    atomic_fetch_add(&g_saved, 1);
}
int nvk_prog_warm_save_periodic(void) {
    atomic_fetch_add(&g_periodic_prog_calls, 1);
    return 0;
}
int nvk_shader_warm_quiesce(uint32_t budget_ms) { (void)budget_ms; atomic_fetch_add(&g_quiesced, 1); return 0; }
void nvk_prog_warm_stats(struct nvk_prog_warm_stats *o) {
    if (!o) return;
    memset(o, 0, sizeof *o);
    o->loaded = (uint64_t)g_prog_total;
    o->recorded = (uint64_t)atomic_load(&g_periodic_prog_calls);  // 纯热度每轮也有记录
    o->built = (uint64_t)atomic_load(&g_prog_built);
    o->failed = (uint64_t)atomic_load(&g_prog_failed);
    o->pending = (uint64_t)(g_prog_total - g_prog_taken);
    o->recorded += atomic_load(&g_prog_touch);
    o->changed = atomic_load(&g_prog_changed);
}

int nvk_pipe_warm_load(void) { return g_pipe_total; }
static atomic_int g_pipe_pending_reads;   // 预热线程读管线预算的次数：nvn_warm.c 只在开局冻结预算时读一次（紧跟程序预算之后）
int nvk_pipe_warm_pending(void) { atomic_fetch_add(&g_pipe_pending_reads, 1); return g_pipe_total - g_pipe_taken; }
int nvk_pipe_warm_take(struct nvk_pipe_rec *out) {
    if (g_pipe_taken >= g_pipe_total) return 0;
    // 程序没走完就取管线 = 违约。「走完」按本局预热集算：开局冻结之后游戏追加的身份不在这一轮里（冻结用例追加了 50 条）
    const int prog_need = g_prog_frozen > 0 && g_prog_frozen < g_prog_total ? g_prog_frozen : g_prog_total;
    if (g_prog_taken < prog_need) atomic_store(&g_order_violation, 1);
    memset(out, 0, sizeof *out);
    const int idx = g_pipe_taken++;
    if (getenv("NVK_TEST_ALIAS_FIRST")) {
        // 16 条管线：前 4 条引用代表程序（0, 1），后 12 条（> WARM_RETRY=8）引用变体程序（0xA0..0xA3）
        out->prog_identity[0] = (uint8_t)(idx < 4 ? (idx & 1) : (0xA0 + ((idx - 4) & 3)));
        return 1;
    }
    out->prog_identity[0] = (uint8_t)idx;
    return 1;
}
static void warm_list_done_check(void) { assert(g_prog_taken == g_prog_total && g_pipe_taken == g_pipe_total && "recipes run after last session's list"); }
int nvk_pipe_warm_build(const struct nvk_pipe_rec *rec) {
    if (retry_mode) return delayed_publish(rec->prog_identity[0]);
    take_token();
    if (getenv("NVK_TEST_ALIAS_FIRST")) {
        if (!atomic_load(&g_alias_published[rec->prog_identity[0]])) {
            atomic_fetch_add(&g_pipe_rc1_count, 1);
            return 1;
        }
        atomic_fetch_add(&g_pipe_built, 1);
        return 0;
    }
    if (rec->prog_identity[0] == 1) return -1;               // 一条固定失败
    atomic_fetch_add(&g_pipe_built, 1);
    return 0;
}
void nvk_pipe_warm_note(const nvn_gpu_pipe_desc *d, const uint8_t prog_identity[32]) { (void)d; (void)prog_identity; }
void nvk_pipe_warm_save(void) { atomic_fetch_add(&g_saved, 1); }
int nvk_pipe_warm_save_periodic(void) {
    atomic_fetch_add(&g_periodic_pipe_calls, 1);
    return getenv("NVK_TEST_PERIODIC_PUBLISH") != NULL;
}
void nvk_pipe_warm_stats(struct nvk_pipe_warm_stats *o) {
    if (!o) return;
    memset(o, 0, sizeof *o);
    o->save_ok = 2; o->saved_bytes = 808; o->saved_entries = 2;
    o->loaded = (uint64_t)g_pipe_total;
    o->built = (uint64_t)atomic_load(&g_pipe_built);
    o->pending = (uint64_t)(g_pipe_total - g_pipe_taken);
    o->recorded = atomic_load(&g_pipe_recorded);
}

// ---- 用例 ----
static void wait_idle(int ms) {
    for (int i = 0; i < ms; i++) { if (!nvk_warm_active()) return; usleep(1000); }
}

// 关掉开关：不起线程（进程内开关不变，只在本进程第一次 start 时读，所以单独一个进程跑）。
// 没有预热线程时清单落盘归一次性 saver：快落盘必须返回 0（预算内写完）。
static void t_disable(int delay_us) {
    atomic_store(&g_save_delay_us, delay_us);
    nvk_warm_start();
    assert(!nvk_warm_active());
    int64_t t0 = now_ms();
    int rc = nvk_warm_stop();
    int64_t dt = now_ms() - t0;
    assert(atomic_load(&hints_closed));
    printf("无预热线程（快落盘）：Stop 耗时 %lld 毫秒、返回 %d\n", (long long)dt, rc);
    // 有界由 Stop 自己的 500 毫秒统一截止保证、它的结论就是返回码：0 = 截止内写完。不再另卡墙钟（进程被停顿几秒就假红）
    assert(rc == 0);        // saver 在预算内把清单写完
    assert(atomic_load(&g_saved) >= 1);
    assert(strstr(g_stop_line, "清单落盘 完成") != NULL);
    assert(atomic_load(&g_creation_feedback_reported));
    assert(atomic_load(&g_cache_lane_reported) == diag_on(NVN_DIAG_LONGFRAME));
    printf("t_disable ok（debug.s2a.nvk_warm=0 时不起线程，落盘归一次性 saver）\n");
}

// 没有预热线程 + 慢落盘：Stop 起一次性 saver，自己仍不做文件 IO（复核的 900 毫秒不进交互路径）。
static void t_stop_without_thread_slow(void) {
    atomic_store(&g_save_delay_us, SLOW_SAVE_US);
    nvk_warm_start();
    assert(!nvk_warm_active());
    int64_t t0 = now_ms();
    int rc = nvk_warm_stop();
    int64_t dt = now_ms() - t0;
    printf("无预热线程 + 慢落盘：Stop 耗时 %lld 毫秒、返回 %d\n", (long long)dt, rc);
    assert(rc == 1);        // 预算内没写完
    // 「没等这次落盘」按事件判（下一条 g_saved == 0：Stop 返回时 3 秒的写盘还没结束），不另卡墙钟上沿（负载高就误红）
    assert(atomic_load(&g_saved) == 0);
    assert(atomic_load(&g_red_seen) == 1);
    assert(strstr(g_stop_line, "清单落盘 未完成") != NULL);
    int waited = 0;
    while (waited < 6000 && atomic_load(&g_saved) == 0) { usleep(1000); waited++; }
    assert(atomic_load(&g_saved) >= 1);   // saver 在后台把它写完了（旧文件在此之前保留）
    printf("t_stop_without_thread_slow ok（saver 在 %d 毫秒内写完清单）\n", waited);
}

// 慢落盘（900 毫秒）+ 有预热线程：落盘归预热线程的退出路径，Stop 只等标志 → 有界返回 1。
// 这条用例就是复核 stop_budget_probe 的等价断言：修前 Stop 在调用线程上同步 save，实测 900–1050 毫秒。
static void t_stop_budget_slow(void) {
    atomic_store(&g_save_delay_us, SLOW_SAVE_US);
    nvk_warm_start();
    for (int i = 0; i < 2000 && !nvk_warm_active(); i++) usleep(1000);
    assert(nvk_warm_active());
    usleep(20000);   // 让载入/预热先跑起来，Stop 落在它工作期间
    int64_t t0 = now_ms();
    int rc = nvk_warm_stop();
    int64_t dt = now_ms() - t0;
    printf("慢落盘：Stop 耗时 %lld 毫秒、返回 %d\n", (long long)dt, rc);
    assert(rc == 1);        // 预算内没完成
    // 「没等这次落盘」按事件判（下一条 g_saved == 0：Stop 返回时 3 秒的写盘还没结束），不另卡墙钟上沿（负载高就误红）
    assert(atomic_load(&g_saved) == 0);   // 到点时 3 秒的写盘还没结束
    assert(atomic_load(&g_red_seen) == 1);
    assert(strstr(g_stop_line, "清单落盘 未完成") != NULL);
    // 到期 detach 交还，后台继续收尾：预热线程退出前把清单写完，之后 active 归 0。
    int waited = 0;
    while (waited < 6000 && (atomic_load(&g_saved) == 0 || nvk_warm_active())) { usleep(1000); waited++; }
    assert(atomic_load(&g_saved) >= 1);
    assert(!nvk_warm_active());
    printf("t_stop_budget_slow ok（后台在 %d 毫秒内写完清单并退出，旧文件在此之前保留）\n", waited);
}

// 本局预热集在开局冻结：预热进行中游戏继续产生新身份（g_*_total 增长）不得扩集，否则预热线程
// 会跟着游戏无限跑、跟它抢核（真机：第二次启动预热到 105 秒还在跑，帧率 22.6 → 18.0）。
static void t_order_and_counts(void) {
    g_flag = 1;
    g_prog_taken = g_pipe_taken = 0;
    const int prog0 = g_prog_total, pipe0 = g_pipe_total;
    g_alias_total = 3; g_alias_taken = 0; g_prog_frozen = prog0; g_pipe_frozen = pipe0;
    atomic_store(&g_retry_prog, 2);
    atomic_store(&g_prog_built, 0); atomic_store(&g_prog_failed, 0);
    atomic_store(&g_pipe_built, 0); atomic_store(&g_pipe_failed, 0);
    memset((void *)g_prog_attempts, 0, sizeof g_prog_attempts);
    const int reads0 = atomic_load(&g_pipe_pending_reads);
    atomic_store(&g_take_gate, 1);
    nvk_warm_start();
    // 预热线程冻结预算（读过程序、管线预算）之后，模拟游戏持续产生新身份：预热集不得因此扩大。
    // 按冻结这一事件同步，不按墙钟猜：原先睡 2 毫秒，门禁满载时预热线程还没冻结，读到的预算已含追加的 50 条（12-11 main 先红后绿）。
    for (int i = 0; i < 10000 && atomic_load(&g_pipe_pending_reads) == reads0; i++) usleep(1000);
    assert(atomic_load(&g_pipe_pending_reads) > reads0);   // 10 秒内预热线程必须走到冻结点
    g_prog_total = prog0 + 50;
    g_pipe_total = pipe0 + 50;
    atomic_store(&g_take_gate, 0);   // 追加完才放行取：不冻结的实现此时会把追加的 50 条也取走
    for (int i = 0; i < 3000; i++) { if (g_prog_taken >= prog0 && g_pipe_taken >= pipe0) break; usleep(1000); }
    wait_idle(2000);
    assert(atomic_load(&g_order_violation) == 0);          // 程序先于管线
    g_prog_total = prog0;   // 断言用开局冻结的那批（之后追加的 50 条不该被取走）
    g_pipe_total = pipe0;
    assert(g_prog_taken == prog0);
    assert(g_pipe_taken == pipe0);
    assert(atomic_load(&g_prog_built) == g_prog_total - 1);  // 一条固定失败
    assert(atomic_load(&g_pipe_built) == g_pipe_total - 1);
    assert(g_alias_taken == g_alias_total && atomic_load(&g_alias_builds) == g_alias_total);   // 变体尾档全部取走、各建一次（不重试）
    assert(atomic_load(&g_alias_order_violation) == 0);    // 变体在代表程序与全部管线之后
    for (int i = 0; i < g_prog_total; i++)
        if (i != 3) assert(atomic_load(&g_prog_attempts[i]) >= 3);   // 在途重试确实发生过
    struct nvk_warm_totals tt;
    nvk_warm_totals(&tt);
    assert(tt.prog_built == (uint64_t)(g_prog_total - 1));
    assert(tt.pipe_built == (uint64_t)(g_pipe_total - 1));
    // 清单跑完不等于线程退休：它还要负责周期性把本局新记录落盘（玩家/bench 直接杀进程时没有 Stop）。
    // 修前这里会在清单排空后立刻退出（active=0），记录只能等 Stop——真机上就丢过整份清单。
    {
        int waited = 0;
        while (waited < 3000 && !nvk_warm_active()) { usleep(1000); waited++; }
        if (!nvk_warm_active()) { while (waited < 3000) { usleep(1000); waited++; } }
        assert(nvk_warm_active() == 1);   // 清单完成后线程仍在（等 Stop + 定期落盘）
    }
    if (getenv("NVK_TEST_PERIODIC")) {
        const int64_t deadline = now_ms() + 15000;
        while (!atomic_load(&g_periodic_pipe_calls) && now_ms() < deadline) usleep(10000);
        assert(atomic_load(&g_periodic_prog_calls) == 1);
        assert(atomic_load(&g_periodic_pipe_calls) == 1);
        assert(atomic_load(&g_saved) == 0);   // 定期调度不能提前走停局入口
    }
    // Stop 有界：清单早已跑完，stop 只等线程退出 + 静默 + 等落盘完成（落盘在预热线程上做），必须很快返回。
    int64_t t0 = now_ms();
    int rc = nvk_warm_stop();
    int64_t dt = now_ms() - t0;
    printf("快落盘：Stop 耗时 %lld 毫秒、返回 %d\n", (long long)dt, rc);
    assert(rc == 0);                             // 已静默且清单落盘完成（返回 0 = Stop 自己的 500 毫秒统一截止内完成；不另卡墙钟）
    assert(!nvk_warm_active());
    assert(atomic_load(&g_saved) == 2);          // 两个 owner 都走停局入口
    if (getenv("NVK_TEST_PERIODIC")) {
        assert((atomic_load(&g_periodic_lane_logs) > 0) == diag_on(NVN_DIAG_LONGFRAME));
        assert(atomic_load(&g_periodic_save_logs) == (getenv("NVK_TEST_PERIODIC_PUBLISH") != NULL));
    }
    assert(atomic_load(&g_quiesced) >= 1);
    assert(atomic_load(&g_red_seen) == 0);       // 快路径不打红
    assert(strstr(g_stop_line, "清单落盘 完成") != NULL);
    assert(atomic_load(&g_creation_feedback_reported));
    assert(atomic_load(&g_cache_lane_reported) == diag_on(NVN_DIAG_LONGFRAME));
    assert(strstr(g_stop_line, "detach 累计") != NULL);   // 读数行里有 detach 计数
    // 幂等：收干净之后再调一次必须直接返回 0（会话 request_stop 与 destroy 会各调一次）。
    //   判「没再走一遍收尾」：不再静默、不再落盘、不再出停局读数行（原判 ≤20 毫秒，进程被停顿就假红）
    const int quiesced1 = atomic_load(&g_quiesced), saved1 = atomic_load(&g_saved), lines1 = atomic_load(&g_stop_lines);
    assert(lines1 == 1);
    rc = nvk_warm_stop();
    assert(rc == 0);
    assert(atomic_load(&g_quiesced) == quiesced1 && atomic_load(&g_saved) == saved1 && atomic_load(&g_stop_lines) == lines1);
    printf("t_order_and_counts ok (prog %llu pipe %llu why %d)\n",
           (unsigned long long)tt.prog_built, (unsigned long long)tt.pipe_built, tt.why);
}

// 场景 8：进度读数。清单 6 条程序（3 号固定失败）+ 4 条管线（1 号固定失败），不重试；每条 build 拿一张票。
//   期望（手算）：开始前 NONE / 0 / 0；发 2 张 → BG、total 10、done 2；停 2.5 秒（> 2 秒窗口）→ rate 恰为 0；
//   再发 4 张（程序 2–5，含失败的 3 号）→ done 6，窗口内最早样本在 2 秒内、完成数 2 → rate = 4 / ≤2 秒 ≥ 2.0；
//   读的一侧每 0.1 秒采一次，最早样本离窗口边沿不超过一两个采样间隔 → rate ≤ 2.5；再发 4 张 → DONE、done 10、rate 0
static int wait_done(long want, int ms, s2a_warm_state *w) {
    for (int i = 0; i < ms; i++) {
        s2a_warm_progress(w);
        if (w->done == want) return 1;
        usleep(1000);
    }
    return 0;
}
static void t_progress(void) {
    s2a_warm_state w;
    atomic_store(&g_retry_prog, 0);
    atomic_store(&g_fake_first_pend, 3);
    assert(s2a_warm_progress(NULL) == 0);
    assert(s2a_warm_progress(&w) == 1);
    printf("开始前：phase %d total %ld done %ld rate %.3f elapsed %.3f pending_first %ld\n", w.phase, w.total, w.done, w.rate, w.elapsed, w.pending_first);
    assert(w.phase == WARM_NONE && w.total == 0 && w.done == 0 && w.rate == 0 && w.elapsed == 0);
    assert(w.pending_first == 3);   // 与 phase 无关，没有清单时也照填
    atomic_store(&g_tokens, 2);
    nvk_warm_start();
    int ok = wait_done(2, 3000, &w);
    printf("发 2 张：phase %d why %d total %ld done %ld\n", w.phase, w.why, w.total, w.done);
    assert(ok);
    assert(w.phase == WARM_BG && w.why == WARM_WHY_CONFIG && w.total == 10);
    for (int i = 0; i < 25; i++) {   // 2.5 秒，读的一侧每 0.1 秒采一次样
        usleep(100000);
        s2a_warm_progress(&w);
        assert(w.done == 2);   // 没发票就不许多走
    }
    printf("停 2.5 秒：done %ld rate %.6f elapsed %.3f\n", w.done, w.rate, w.elapsed);
    assert(w.rate == 0.0);
    assert(w.elapsed >= 2.5);
    atomic_fetch_add(&g_tokens, 4);
    ok = wait_done(6, 3000, &w);
    printf("再发 4 张：phase %d done %ld rate %.4f\n", w.phase, w.done, w.rate);
    assert(ok);
    assert(w.phase == WARM_BG && w.total == 10);
    assert(w.rate >= 2.0 && w.rate <= 2.5);
    atomic_store(&g_fake_first_pend, 0);
    atomic_fetch_add(&g_tokens, 4);
    for (int i = 0; i < 3000; i++) { s2a_warm_progress(&w); if (w.phase == WARM_DONE) break; usleep(1000); }
    printf("再发 4 张：phase %d total %ld done %ld rate %.4f pending_first %ld\n", w.phase, w.total, w.done, w.rate, w.pending_first);
    assert(w.phase == WARM_DONE && w.total == 10 && w.done == 10 && w.rate == 0 && w.pending_first == 0);
    assert(nvk_warm_stop() == 0);
    printf("t_progress ok\n");
}

// 场景 9：两个线程不停读进度，同时预热照常跑完（带在途重试）。配 -fsanitize=thread 跑，期望 0 告警；
//   读到的 done 单调不减、不超过 total（有 total 之后）
static atomic_int g_race_stop;
static void *race_reader(void *unused) {
    (void)unused;
    long last = 0, reads = 0;
    while (!atomic_load(&g_race_stop)) {
        s2a_warm_state w;
        s2a_warm_progress(&w);
        assert(w.done >= last);
        if (w.total) assert(w.done <= w.total);
        last = w.done; reads++;
    }
    return (void *)(intptr_t)reads;
}
static void t_progress_race(void) {
    atomic_store(&g_retry_prog, 2);
    pthread_t r[2];
    for (int i = 0; i < 2; i++) assert(pthread_create(&r[i], NULL, race_reader, NULL) == 0);
    nvk_warm_start();
    s2a_warm_state w;
    for (int i = 0; i < 5000; i++) { s2a_warm_progress(&w); if (w.phase == WARM_DONE) break; usleep(1000); }
    assert(w.phase == WARM_DONE && w.done == 10 && w.total == 10);
    assert(nvk_warm_stop() == 0);
    atomic_store(&g_race_stop, 1);
    long reads = 0;
    for (int i = 0; i < 2; i++) { void *n; pthread_join(r[i], &n); reads += (long)(intptr_t)n; }
    printf("t_progress_race ok（两个读线程共读 %ld 次，done %ld / total %ld）\n", reads, w.done, w.total);
}

// stop：0 = 建完收尾；1 = 建第一份时停局；2 = 池没起来（配方不建、不收尾，计划照常释放）
static void t_libpack_gfx(int stop) {
    g_gfx_test = 1;
    g_gfx_stop = stop == 1;
    atomic_store(&g_pool_fail, stop == 2);
    nvk_warm_start();
    if (stop == 2) {
        s2a_warm_state w;
        assert(wait_done(10, 3000, &w));
        for (int i = 0; i < 3000 && !atomic_load(&hints_closed); ++i) usleep(1000);
        assert(atomic_load(&hints_closed) && "no pool, no hint consumer");
        assert(nvk_warm_stop() == 0);
        assert(!atomic_load(&g_gfx_begun) && !atomic_load(&g_gfx_finished) && !atomic_load(&g_gfx_persisted));
        assert(atomic_load(&g_gfx_ended) == 1);
        printf("LibPack graphics background: pool unavailable -> built=0 finished=0 released=1\n");
        return;
    }
    if (stop) {
        int64_t deadline = now_ms() + 3000;
        while (!atomic_load(&g_gfx_begun) && now_ms() < deadline) usleep(1000);
        assert(atomic_load(&g_gfx_begun) == 1);
    } else {
        s2a_warm_state w;
        assert(wait_done(12, 3000, &w) && w.total == 12);
        // 进度先到 12，收尾（finished + 落盘）在预热线程看到池里各路都退了之后：等到它，再停局
        int64_t deadline = now_ms() + 3000;
        while (!atomic_load(&g_gfx_persisted) && now_ms() < deadline) usleep(1000);
    }
    assert(nvk_warm_stop() == 0);
    assert(atomic_load(&g_gfx_built) == (stop ? 1 : 2));
    assert(atomic_load(&g_gfx_finished) == !stop);
    assert((atomic_load(&g_gfx_persisted) != 0) == !stop);
    assert(atomic_load(&g_gfx_ended) == 1);
    printf("LibPack graphics background: built=%d finished=%d persisted=%d released=1\n",
           atomic_load(&g_gfx_built), atomic_load(&g_gfx_finished), atomic_load(&g_gfx_persisted));
}

static void t_alias_first(const char *mode) {
    const int is_legacy = !strcmp(mode, "legacy");
    atomic_store(&g_alias_first_flag, is_legacy ? 0 : -1);   // -1 = 验证缺省值必须为 1
    g_prog_total = 2;
    g_alias_total = 4;
    g_pipe_total = 16;   // 4 条代表管线 + 12 条变体管线（> WARM_RETRY=8）
    g_prog_frozen = g_prog_total;
    g_pipe_frozen = g_pipe_total;
    g_prog_taken = g_alias_taken = g_pipe_taken = 0;
    atomic_store(&g_retry_prog, 0);
    const int64_t t0 = now_ms();
    nvk_warm_start();
    s2a_warm_state w;
    for (int i = 0; i < 10000; i++) {
        s2a_warm_progress(&w);
        if (w.phase == WARM_DONE) break;
        usleep(1000);
    }
    const int64_t dt = now_ms() - t0;
    assert(w.phase == WARM_DONE);
    struct nvk_warm_totals tt;
    nvk_warm_totals(&tt);
    assert(nvk_warm_stop() == 0);
    char pline[1536];
    pthread_mutex_lock(&g_log_mu);
    snprintf(pline, sizeof pline, "%s", g_progress_line);
    pthread_mutex_unlock(&g_log_mu);
    printf("alias_first mode=%s dt=%lldms pipe_built=%llu pipe_failed=%llu rc1=%d alias_builds=%d\n",
           mode, (long long)dt, (unsigned long long)tt.pipe_built, (unsigned long long)tt.pipe_failed,
           atomic_load(&g_pipe_rc1_count), atomic_load(&g_alias_builds));
    assert(atomic_load(&g_alias_builds) == 4);
    assert(atomic_load(&g_alias_order_violation) == 0);
    if (is_legacy) {
        // 旧顺序仍先发 12 条未就绪配方。退避时能发布变体，槽内 8 条随即命中，只有溢出的 4 条失败。
        assert(tt.pipe_built == 12);
        assert(tt.pipe_failed == 4);
        assert(atomic_load(&g_pipe_rc1_count) >= 12);
        assert(strstr(pline, "管线 载入 16 / 记录 0 / 建 12 / 失败 4") != NULL);
        assert(strstr(pline, "重试溢出丢弃 程序 0 / 管线 4") != NULL);
    } else {
        assert(tt.pipe_built == 16);
        assert(tt.pipe_failed == 0);
        assert(atomic_load(&g_pipe_rc1_count) == 0);
        // 没有 5 秒空等由计数判（rc1 = 0、建 16 / 失败 0），不另卡墙钟上沿
        assert(strstr(pline, "管线 载入 16 / 记录 0 / 建 16 / 失败 0") != NULL);
        assert(strstr(pline, "重试溢出丢弃 程序 0 / 管线 0") != NULL);
    }
    printf("t_alias_first(%s) ok\n", mode);
}

// 成批新配方提前落盘（nvn_warm_burst.h，合同：安静 2 秒、离上次落盘 ≥ 5 秒、至少 16 条）：开局后马上收 40 条新配方，
//   开局 5 秒（离开局时那次「上次落盘」满 5 秒，40 条早已安静 2 秒）就该落一次，不等开局 10 秒的第一次定期落盘。
//   期望手算：首行出现在开局后 [5000, 9000) 毫秒（上界留出 1 秒调度余量、仍在 10 秒定期之前），且只 1 行（之后没新配方）。
//   on = 缺省开（一批管线新配方）；prog = 一批程序清单载荷变更（管线 0 条：安卓上新内容几乎全在程序清单）；
//   hot = 程序只被反复使用（recorded 涨 4000、载荷不变）→ 10 秒前 0 行；off = nvk_warm_burst_save=0：10 秒前 0 行。
//   负对照 -DNVN_WARM_NEG_NO_BURST 跑 on 必红。
static void t_burst(const char *mode) {
    const int on = strcmp(mode, "off") != 0, expect = !strcmp(mode, "on") || !strcmp(mode, "prog");
    g_flag = 1;
    atomic_store(&g_burst_flag, on);
    atomic_store(&g_pipe_recorded, 0); atomic_store(&g_prog_changed, 0); atomic_store(&g_prog_touch, 0);
    atomic_store(&g_burst_logs, 0); atomic_store(&g_burst_first_ms, 0);
    const int64_t t0 = now_ms();
    nvk_warm_start();
    if (!strcmp(mode, "prog")) atomic_store(&g_prog_changed, 40);        // 进新区域：一批 40 份新程序
    else if (!strcmp(mode, "hot")) atomic_store(&g_prog_touch, 4000);    // 只是老程序被反复用：热度变、载荷不变
    else atomic_store(&g_pipe_recorded, 40);                             // 进新区域：一批 40 条首遇管线
    while (now_ms() - t0 < 9500) usleep(10000);
    const int64_t first = atomic_load(&g_burst_first_ms), dt = first ? first - t0 : -1;
    printf("成批新配方（%s）：提前落盘 %d 行，首行在开局后 %lld 毫秒\n", mode, atomic_load(&g_burst_logs), (long long)dt);
    if (expect) {
        assert(atomic_load(&g_burst_logs) == 1 && "burst save: one early save before the 10 s periodic");
        assert(dt >= 5000);   // 上沿不卡（负载高就误红）：走的是成批这条路由日志行区分（定期落盘是另一种行），9.5 秒内恰 1 行
    } else {
        assert(atomic_load(&g_burst_logs) == 0);
    }
    assert(nvk_warm_stop() == 0);
}

// 驱动管线缓存成批提前写出（warm_tick_plc）：开局即在绘制路径建 40 条（一批首遇计算管线），之后再没新的绘制路径新建。
//   期望手算：协调线程下一轮就叫（不等安静；距上次叫的 5 秒门对第一次不起作用），首次在开局后 [0, 1000) 毫秒，9.5 秒内只 1 次；
//   不等 10 秒的预热清单定期落盘。
//   plctrickle = 绘制路径每 300 毫秒新建 1 条、一直不停（真机首遇一批拖十几秒）：第 4 条在约 1200 毫秒 → 叫；5 秒门 → 约 6200 毫秒再叫；
//     下一次要 ≥ 11200 毫秒，9.5 秒内恰 2 次。负对照 -DWARM_PLC_QUIET_MS=2000（第二版「等安静」）跑 plctrickle 必红（一次都不叫）。
//   plc = 缺省开；plcmix = 同时预热线程每 50 毫秒建 1 条（created 一直在涨，真机冷局就是这样）：照样 1 次、同一窗口——
//     第一版数总数，这一档永远等不到安静（vivo pb_C2 一次没叫）；plcwarm = 只有预热建、绘制路径 0 条：0 次；
//   plcoff = nvk_warm_burst_save=0：0 次；plcbusy = 后端一直在写：0 次（不叫第二份）。
//   负对照 -DNVN_WARM_NEG_NO_BURST 跑 plc 必红（只剩后端「建管线那一刻」的判，桩里不建 = 永远不写）。
static atomic_int g_plc_feed_stop;
static void *plc_feed(void *arg) {   // 预热线程持续建管线的替身：经缓存建出条数每 50 毫秒 +1
    (void)arg;
    while (!atomic_load(&g_plc_feed_stop)) { atomic_fetch_add(&g_plc_created, 1); usleep(50000); }
    return NULL;
}
static void t_plc(const char *mode) {
    g_flag = 1;
    atomic_store(&g_burst_flag, strcmp(mode, "plcoff") != 0);
    atomic_store(&g_plc_created, 0); atomic_store(&g_plc_committed, 0); atomic_store(&g_plc_kicks, 0);
    atomic_store(&g_plc_first_kick_ms, 0); atomic_store(&g_plc_busy, !strcmp(mode, "plcbusy"));
    atomic_store(&g_plc_draw, 0); atomic_store(&g_plc_feed_stop, 0);
    atomic_store(&g_draw_save_logs, 0); atomic_store(&g_draw_save_first_ms, 0);
    const int feed = !strcmp(mode, "plcmix") || !strcmp(mode, "plcwarm"), trickle = !strcmp(mode, "plctrickle");
    pthread_t feeder;
    const int64_t t0 = now_ms();
    nvk_warm_start();
    if (feed) assert(pthread_create(&feeder, NULL, plc_feed, NULL) == 0);
    if (strcmp(mode, "plcwarm") && !trickle) { atomic_fetch_add(&g_plc_created, 40); atomic_store(&g_plc_draw, 40); }
    for (int64_t next = t0 + 300; now_ms() - t0 < 9500; usleep(10000))
        if (trickle && now_ms() >= next) { next += 300; atomic_fetch_add(&g_plc_created, 1); atomic_fetch_add(&g_plc_draw, 1); }
    if (feed) { atomic_store(&g_plc_feed_stop, 1); pthread_join(feeder, NULL); }
    const int64_t first = atomic_load(&g_plc_first_kick_ms), dt = first ? first - t0 : -1;
    const int64_t sfirst = atomic_load(&g_draw_save_first_ms), sdt = sfirst ? sfirst - t0 : -1;
    printf("驱动缓存成批写出（%s）：叫写出 %d 次，首次在开局后 %lld 毫秒；清单绘制路径新建后落盘 %d 次，首次 %lld 毫秒\n", mode,
           atomic_load(&g_plc_kicks), (long long)dt, atomic_load(&g_draw_save_logs), (long long)sdt);
    if (!strcmp(mode, "plc") || !strcmp(mode, "plcmix")) {
        assert(atomic_load(&g_plc_kicks) == 1 && "plc burst: one early driver cache write");
        assert(dt >= 0);   // 不等安静由 plcmix（一直在建、永不安静）照样叫 1 次判，不另卡 1 秒上沿
    } else if (trickle) {
        assert(atomic_load(&g_plc_kicks) == 2 && "plc trickle: a write every 5 s while first-use builds keep coming");
        assert(dt >= 1000);   // 不等安静由「9.5 秒内恰 2 次」判（等安静的写法一次都不叫，见负对照），不另卡 2.5 秒上沿
    } else {
        assert(atomic_load(&g_plc_kicks) == 0);
    }
    // 清单那条同判据（≥ 4 条、不等安静），但 5 秒门从「上次落盘」算、开局时刻就算一次（last_save 初值 = 开局）：
    //   一批在开局即来 → 约 5000 毫秒落 1 次，期望 [5000, 6000)；下一次要 ≥ 10 秒，9.5 秒内只 1 次。零星新建同样 1 次、同一窗口
    //   （清单 30 秒定期在单测里是 10 秒，到不了）。busy 只挡驱动缓存、不挡清单：plcbusy 照样 1 次。
    if (!strcmp(mode, "plc") || !strcmp(mode, "plcmix") || !strcmp(mode, "plcbusy") || trickle) {
        assert(atomic_load(&g_draw_save_logs) == 1 && "draw batch: one early manifest save");
        assert(sdt >= 5000);   // 5 秒门是下沿；上沿不卡：走的是绘制路径这条由日志行区分，9.5 秒内恰 1 行
    } else {
        assert(atomic_load(&g_draw_save_logs) == 0);
    }
    assert(nvk_warm_stop() == 0);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);   // 断言跳 abort 时不丢读数行（负对照要看到真实的 Stop 耗时）
    g_nvn_diag = getenv("NVK_TEST_LONGFRAME") ? NVN_DIAG_LONGFRAME : 0;
    const char *off = getenv("NVK_WARM_OFF");
    const char *slow = getenv("NVK_WARM_SLOW_SAVE_US");
    const int delay_us = slow && slow[0] ? atoi(slow) : 0;
    g_flag = off && off[0] == '1' ? 0 : 1;
    if (getenv("NVK_TEST_STOP_ONLY")) {
        assert(nvk_warm_stop() == 0 && atomic_load(&g_saved));
        assert(atomic_load(&hints_closed) && "stop without start");
        return 0;
    }
    if (getenv("NVK_TEST_RETRY_CLOCK")) {
        const char *kind = getenv("NVK_TEST_RETRY_CLOCK");
        retry_mode = strstr(kind, "-timeout") ? 2 : 1;
        g_prog_total = !strncmp(kind, "prog", 4) ? 2 : 0;
        g_pipe_total = 2 - g_prog_total;
        nvk_warm_start();
        s2a_warm_state w = {0};
        for (int i = 0; i < 5000; i++) {
            s2a_warm_progress(&w);
            if (w.phase == WARM_DONE) break;
            usleep(1000);
        }
        assert(nvk_warm_stop() == 0 && atomic_load(&g_saved));
        assert(w.phase == WARM_DONE && w.done == 2);
        assert(atomic_load(&retry_ok) == 3 - retry_mode && retry_first == 1 && retry_at[1] == 5 &&
               "ready retry blocked by slot zero");
        if (retry_mode == 2) assert(retry_at[0] == (g_prog_total ? 20000 : 5000));
        printf("delayed publish first=%d attempts=%d/%d\n", retry_first, retry_count[0], retry_count[1]);
        return 0;
    }
    const char *af = getenv("NVK_TEST_ALIAS_FIRST");
    if (af) { t_alias_first(af); return 0; }
    const char *gfx = getenv("NVK_TEST_LIBPACK_GFX");
    if (gfx) { t_libpack_gfx(!strcmp(gfx, "stop") ? 1 : !strcmp(gfx, "nopool") ? 2 : 0); return 0; }
    const char *burst = getenv("NVK_TEST_BURST");
    if (burst && !strncmp(burst, "plc", 3)) { t_plc(burst); printf("nvk warm scheduler test: ok（驱动缓存 %s）\n", burst); return 0; }
    if (burst) { t_burst(burst); printf("nvk warm scheduler test: ok（成批落盘 %s）\n", burst); return 0; }
    if (getenv("NVK_TEST_PROGRESS")) { t_progress(); printf("nvk warm scheduler test: ok（进度）\n"); return 0; }
    if (getenv("NVK_TEST_PROGRESS_RACE")) { t_progress_race(); printf("nvk warm scheduler test: ok（进度并发）\n"); return 0; }
    if (!g_flag) {
        // 没有预热线程：快落盘走 saver 断言返回 0；慢落盘断言有界返回 1（前台绝不写盘）。
        if (delay_us > 0) t_stop_without_thread_slow(); else t_disable(0);
        printf("nvk warm scheduler test: ok（关）\n");
        return 0;
    }
    if (delay_us > 0) {
        t_stop_budget_slow();
        printf("nvk warm scheduler test: ok（慢落盘 3 秒）\n");
        return 0;
    }
    if (getenv("NVK_TEST_GPL_WARM")) {
        g_gpl_warm_test = 1;
        g_prog_total = 4; g_pipe_total = 4; g_alias_total = 0;
        g_prog_frozen = g_prog_total; g_pipe_frozen = g_pipe_total;
        atomic_store(&g_retry_prog, 0);
        nvk_warm_start();
        s2a_warm_state w;
        for (int i = 0; i < 5000; i++) { s2a_warm_progress(&w); if (w.phase == WARM_DONE) break; usleep(1000); }
        assert(w.phase == WARM_DONE && w.done == 8);
        assert(atomic_load(&g_gpl_warm_started) == 1);
        assert(atomic_load(&g_gpl_warm_sealed) == 1);
        assert(atomic_load(&g_gpl_warm_seal_order_err) == 0);
        assert(nvk_warm_stop() == 0);
        assert(atomic_load(&g_gpl_warm_stopped) == 1);
        printf("nvk warm scheduler test: ok（GPL warm 并行非阻塞 + seal 时序 + stop 回收）\n");
        return 0;
    }
    t_order_and_counts();
    printf("nvk warm scheduler test: ok\n");
    return 0;
}
