// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// Host + TSan unit test for nvk_gpl_warm.inc (inflight drain / marker persist / blob budget / rapid start-stop):
//   1. Every queued retained shader pair acquires shader_enter() on enqueue and
//      pairs shader_leave() on worker consumption OR nvk_gpl_warm_stop() drain ->
//      nvk_shader_inflight() covers all retained shaders and returns to 0 with 0 leaks.
//   2. Warm-2 marker completion activates when pairs > 0 && !stop_interrupted
//      even if built_tot == 0 (cache hit) OR budget_stop == 1; and startup with
//      before.live_bytes > blob_budget_bytes skips immediately with skip_reason=budget_prev.
//   3. Budget check defers vkGetPipelineCacheData while nvn_vk_pipe_demand_pending() > 0
//      and executes once demand drains to 0, reporting budget_check_ms.
//   4. Rapid start + immediate stop under -fsanitize=thread -> 0 data races, 0 UAF.
//   5. 规范配方进池（nvk_gpl_warm_canon）：每份恰好建一次、同时在建不超过池的路数且真的多路、首遇排队时不开新的、
//      poll 读数（在建 0 / 建完 1 / 撤池 -1）、停局返回时没有一份还在建且之后不再建；已有 GPL 池时不交（响亮报）。
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nvn_backend.h"
#include "nvn_plat.h"
#include "nvn_vk_driver_cache.h"
#include "nvn/nvn_vk_gfx_warm.h"
#include "direct/compile_request.h"
#include "direct/source_store.h"
#include "direct/libpack_vk.h"

// Minimal nvn_hmap mock matching nvk_shader.c's nvn_hmap API
typedef struct {
    uint8_t *slots;
    size_t klen, cap, count;
} nvn_hmap;

static void nvn_hm_init(nvn_hmap *m, size_t klen) {
    memset(m, 0, sizeof *m);
    m->klen = klen;
}
static void *nvn_hm_get(const nvn_hmap *m, const void *k) {
    for (size_t i = 0; i < m->count; i++)
        if (memcmp(m->slots + i * m->klen, k, m->klen) == 0) return (void *)1;
    return NULL;
}
static void nvn_hm_put(nvn_hmap *m, const void *k, void *v) {
    (void)v;
    if (nvn_hm_get(m, k)) return;
    if (m->count == m->cap) {
        size_t ncap = m->cap ? m->cap * 2 : 32;
        m->slots = realloc(m->slots, ncap * m->klen);
        m->cap = ncap;
    }
    memcpy(m->slots + m->count * m->klen, k, m->klen);
    m->count++;
}

// Minimal shader admission & lifecycle mocks matching nvk_shader.c
#define NVK_SHADER_STOP_BIT (1u << 31)
static _Atomic unsigned g_shader_admission;
static int shader_stopped(void) { return (atomic_load(&g_shader_admission) & NVK_SHADER_STOP_BIT) != 0; }
static int shader_enter(void) {
    unsigned s = atomic_load(&g_shader_admission);
    for (;;) {
        if (s & NVK_SHADER_STOP_BIT) return 1;
        if (atomic_compare_exchange_weak(&g_shader_admission, &s, s + 1)) return 0;
    }
}
static void shader_leave(void) { atomic_fetch_sub(&g_shader_admission, 1); }
static unsigned nvk_shader_inflight(void) { return atomic_load(&g_shader_admission) & ~NVK_SHADER_STOP_BIT; }

// Minimal mocks for nvk_shader.c helpers used by nvk_gpl_warm.inc
struct nvn_gpu_shader_s { uint8_t content[32]; _Atomic int refs; };
static _Atomic int g_shader_releases, g_shader_retains, g_content_reads;
void nvn_gpu_vk_shader_retain(nvn_gpu_shader sh) {
    atomic_fetch_add(&g_shader_retains, 1);
    atomic_fetch_add(&sh->refs, 1);
}
void nvn_gpu_shader_release(nvn_gpu_shader sh) {
    if (!sh) return;
    atomic_fetch_add(&g_shader_releases, 1);
    atomic_fetch_sub(&sh->refs, 1);
}
int nvn_gpu_vk_shader_content(nvn_gpu_shader sh, uint8_t out[32]) {
    if (!sh) return 0;
    atomic_fetch_add(&g_content_reads, 1);
    memcpy(out, sh->content, 32);
    return 1;
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int g_supported = 1, g_warm = 1, g_open_calls, g_marker_calls;
static _Atomic int g_flag_workers = 2;
static _Atomic int g_flag_budget_kb = 0;
int nvn_plat_flag(const char *name, int dflt) {
    if (!strcmp(name, "nvk_gpl_warm")) return g_warm;
    if (!strcmp(name, "nvk_gpl_warm_workers")) return atomic_load(&g_flag_workers);
    if (!strcmp(name, "nvk_gpl_warm_blob_budget_kb")) return atomic_load(&g_flag_budget_kb);
    return dflt;
}

static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_last_summary[1024];
static _Atomic int g_summary_seq, g_canon_refused;
void nvn_plat_log(int level, const char *cls, const char *text) {
    (void)cls;
    if (text && strstr(text, "没交进并行预热池") && level == NVN_PLAT_LOG_RED) atomic_fetch_add(&g_canon_refused, 1);
    if (text && strstr(text, "nvk gpl warm: src=")) {
        pthread_mutex_lock(&g_log_mu);
        snprintf(g_last_summary, sizeof g_last_summary, "%s", text);
        pthread_mutex_unlock(&g_log_mu);
        atomic_fetch_add(&g_summary_seq, 1);
    }
}

static _Atomic long g_demand_pending;
long nvn_vk_pipe_demand_pending(void) { return atomic_load(&g_demand_pending); }

static _Atomic int g_cache_loaded_bytes;
static _Atomic int g_cache_live_bytes;
static _Atomic int g_cache_query_count;
static _Atomic int g_cache_query_while_demand;
int nvn_gpu_vk_pipe_cache_status(struct nvk_driver_cache_status *out, int measure) {
    memset(out, 0, sizeof *out);
    out->epoch = 1;
    out->created = 7;
    out->loaded_bytes = (size_t)atomic_load(&g_cache_loaded_bytes);
    out->live_bytes = measure ? (size_t)atomic_load(&g_cache_live_bytes) : 0u;
    if (measure) {
        atomic_fetch_add(&g_cache_query_count, 1);
        if (atomic_load(&g_demand_pending) > 0)
            atomic_fetch_add(&g_cache_query_while_demand, 1);
    }
    return 1;
}
void nvn_gpu_vk_pipe_cache_flush(uint64_t dl) { (void)dl; }

static _Atomic int g_warm_all_hit;
static _Atomic int g_warm_compile_sleep_us;
static _Atomic int g_warm_compile_calls;
int nvn_gpu_vk_gpl_warm_supported(void) { return g_supported; }
int nvn_gpu_vk_gpl_pre_seen(int *out_clip_neg1) { if (out_clip_neg1) *out_clip_neg1 = 0; return 1; }
void nvn_gpu_vk_gpl_warm_stats(uint64_t ins[2], uint64_t hit[2]) { ins[0] = ins[1] = hit[0] = hit[1] = 0; }
uint64_t nvn_gpu_vk_gpl_warm_self_evict(void) { return 0; }
nvn_gpu_rc nvn_gpu_vk_gpl_warm_parts(const nvn_gpu_pipe_desc *d, unsigned mask, uint8_t hit[2], nvn_gpu_err *err) {
    (void)d; (void)mask; (void)err;
    int sl = atomic_load(&g_warm_compile_sleep_us);
    if (sl > 0) usleep((useconds_t)sl);
    atomic_fetch_add(&g_warm_compile_calls, 1);
    int ah = atomic_load(&g_warm_all_hit);
    hit[0] = ah ? 1 : 0;
    hit[1] = ah ? 1 : 0;
    return (nvn_gpu_rc){NVN_GPU_OK};
}

static int depth_clip_cap(void) { return 1; }
static _Atomic int g_libpack_c0_reads;
static _Atomic int g_fu_reflection;
int s2a_direct_provider_compile_context(struct s2a_direct_compile_context *pc) {
    memset(pc, 0, sizeof *pc);
    pc->profile_hash = "test-profile";
    pc->translator_closure = "test-closure";
    return 0;
}

static _Atomic int g_mark_hit_ret;
static _Atomic int g_mark_store_calls;
static void lp_warm_marker(char dir[512], uint8_t mark[32], const char *root, const char *d, const char *v,
                           const struct nvk_driver_cache_status *st, const struct s2a_direct_compile_context *pc) {
    ++g_marker_calls;
    assert(!strcmp(d, "libpack-gpl-warm"));
    (void)root; (void)v; (void)st; (void)pc;
    snprintf(dir, 512, "/tmp/test-mark");
    memset(mark, 0xAB, 32);
}
static int lp_warm_mark_hit(const char *dir, const uint8_t mark[32], const struct nvk_driver_cache_status *st) {
    (void)dir; (void)mark; (void)st;
    return atomic_load(&g_mark_hit_ret);
}
static int lp_warm_mark_store(const char *dir, const uint8_t mark[32], uint64_t ep, uint64_t gen) {
    (void)dir; (void)mark; (void)ep; (void)gen;
    atomic_fetch_add(&g_mark_store_calls, 1);
    return 1;
}

// Stubs for unused TSV/libpack path
enum { RP_PROG_STAGES = 6, LP_BUILD_WARM = 1 };
enum canon_row { CANON_ROW_IGNORE = 0, CANON_ROW_MALFORMED = 1, CANON_ROW_VS_ONLY = 2 };
struct canon_recipe_hint { int dummy; };
struct lp_build_options { int c0_bound; int fu_reflection; int gpl_warm; };
struct entry { int failed; int link_padded; struct { nvn_gpu_shader sh[6]; } prog; };
static int canon_pair_row(const char *s, size_t n, uint8_t k[2][8]) { (void)s; (void)n; (void)k; return 0; }
static enum canon_row canon_recipe_row(const char *s, size_t n, uint8_t k[2][8], struct canon_recipe_hint *h) {
    (void)s; (void)n; (void)k; (void)h; return CANON_ROW_IGNORE;
}
static int canon_pairs_open(const char *r, const char *n, int ro) { (void)r; (void)n; (void)ro; return -1; }
static struct entry *build_graphics(const uint8_t *b, size_t sz, const struct s2a_source_entry_view *v,
                                    uint32_t m, const uint8_t id[32], int mode, const struct lp_build_options *o) {
    (void)b; (void)sz; (void)v; (void)m; (void)id; (void)mode; (void)o; return NULL;
}
static void entry_free(struct entry *e) { free(e); }
int s2a_libpack_open_root(struct s2a_libpack **out, const char *root, char *dir, size_t dsz, char *why, size_t wsz) {
    ++g_open_calls;
    (void)out; (void)root; (void)dir; (void)dsz; (void)why; (void)wsz; return -1;
}
void s2a_libpack_close(struct s2a_libpack *lp) { (void)lp; }
int s2a_libpack_program_v1(const struct s2a_libpack *lp, const uint8_t keys[6][8], uint32_t mask,
                           const struct s2a_libpack_gfx *gfx, uint32_t abi, const char *ph, const char *tc,
                           uint8_t **out_b, size_t *out_sz, char *why, size_t wsz) {
    (void)lp; (void)keys; (void)mask; (void)gfx; (void)abi; (void)ph; (void)tc;
    (void)out_b; (void)out_sz; (void)why; (void)wsz; return -1;
}

// 规范配方计划替身：nvk_gfx_warm_build 记每份建了几次、同时在建几份（忙等 g_canon_spin_us 微秒，让效率采样像真编译）
#define CANON_N 64
struct nvk_gfx_warm_plan { int tag; };
static struct nvk_gfx_warm_plan g_canon_plan = {7};
static _Atomic int g_canon_seen[CANON_N], g_canon_inflight, g_canon_peak, g_canon_built, g_canon_spin_us;
static _Atomic int g_canon_after_stop, g_canon_stopped, g_canon_while_demand;
void nvk_gfx_warm_build(struct nvk_gfx_warm_plan *plan, size_t index) {
    assert(plan == &g_canon_plan && index < CANON_N);
    if (atomic_load(&g_canon_stopped)) atomic_fetch_add(&g_canon_after_stop, 1);
    if (atomic_load(&g_demand_pending) > 0) atomic_fetch_add(&g_canon_while_demand, 1);
    const int in = atomic_fetch_add(&g_canon_inflight, 1) + 1;
    for (int pk = atomic_load(&g_canon_peak); in > pk && !atomic_compare_exchange_weak(&g_canon_peak, &pk, in);) {}
    const uint64_t until = now_ns() + (uint64_t)atomic_load(&g_canon_spin_us) * 1000u;
    while (now_ns() < until) {}
    atomic_fetch_add(&g_canon_seen[index], 1);
    atomic_fetch_sub(&g_canon_inflight, 1);
    atomic_fetch_add(&g_canon_built, 1);
}
static void canon_reset(int spin_us) {
    for (int i = 0; i < CANON_N; i++) atomic_store(&g_canon_seen[i], 0);
    atomic_store(&g_canon_inflight, 0);
    atomic_store(&g_canon_peak, 0);
    atomic_store(&g_canon_built, 0);
    atomic_store(&g_canon_after_stop, 0);
    atomic_store(&g_canon_stopped, 0);
    atomic_store(&g_canon_while_demand, 0);
    atomic_store(&g_canon_spin_us, spin_us);
}

#include "nvk_gpl_warm.inc"

static void make_sh(struct nvn_gpu_shader_s *s, uint8_t tag, uint8_t idx) {
    memset(s->content, 0, 32);
    s->content[0] = tag;
    s->content[1] = idx;
    atomic_store(&s->refs, 1);
}

static void wait_workers_done(int prev_seq) {
    for (int i = 0; i < 2000; i++) {
        if (atomic_load(&g_summary_seq) > prev_seq) return;
        usleep(1000);
    }
    assert(0 && "timeout waiting for GPL warm workers");
}

static int summary_has(const char *needle) {
    pthread_mutex_lock(&g_log_mu);
    const int ok = strstr(g_last_summary, needle) != NULL;
    pthread_mutex_unlock(&g_log_mu);
    return ok;
}

int main(void) {
    setenv("S2A_SHADER_REVISION_ROOT", "/tmp", 1);

    // Unsupported device and explicit opt-out must return before any marker or data source access.
    struct nvn_gpu_shader_s a, b;
    make_sh(&a, 1, 0);
    make_sh(&b, 2, 0);
    for (int mode = 0; mode < 2; ++mode) {
        g_supported = mode;
        g_warm = !mode;
        assert(!nvk_gpl_warm_start(1, NULL, NULL));
        assert(!g_gplw && !nvk_shader_inflight());
        for (int i = 0; i < 16; ++i)
            assert(!nvk_gpl_warm_retain_pair(&a, &b));
        nvk_gpl_warm_persist();
        assert(!g_marker_calls && !g_open_calls && !atomic_load(&g_mark_store_calls));
        assert(!atomic_load(&g_shader_retains) && !atomic_load(&g_content_reads));
        assert(atomic_load(&a.refs) == 1 && atomic_load(&b.refs) == 1);
    }
    g_warm = 1;
    printf("PASS disabled pool: no file access, no shader retains or content reads\n");

    // A valid completion receipt must bypass the pool and TSV loading.
    atomic_store(&g_mark_hit_ret, 1);
    assert(!nvk_gpl_warm_start(1, NULL, NULL));
    assert(summary_has("skip_reason=marker"));
    assert(!g_gplw && !g_open_calls && g_marker_calls == 1 && !nvk_shader_inflight());
    assert(!nvk_gpl_warm_retain_pair(&a, &b));
    printf("PASS marker hit: no pool, no libpack open\n");

    // No program records or TSV. A late submit after seal/stop must drop both references.
    atomic_store(&g_mark_hit_ret, 0);
    assert(!nvk_gpl_warm_start(0, NULL, NULL));
    assert(summary_has("skip_reason=no_pairs") && summary_has("workers_eff=0"));
    assert(!g_gplw && !nvk_shader_inflight() && !atomic_load(&g_warm_compile_calls));
    assert(!atomic_load(&g_mark_store_calls) && !atomic_load(&g_cache_query_count));
    printf("PASS empty manifest and no TSV: no worker pool\n");

    int empty_seq = atomic_load(&g_summary_seq);
    assert(nvk_gpl_warm_start(1, NULL, NULL));
    assert(nvk_gpl_warm_retain_pair(&a, &b));
    assert(atomic_load(&a.refs) == 2 && atomic_load(&b.refs) == 2);
    nvk_gpl_warm_seal();
    assert(!nvk_gpl_warm_retain_pair(&a, &b));
    wait_workers_done(empty_seq);
    nvk_gpl_warm_persist();
    assert(summary_has("skip_reason=no_pairs") && summary_has("pairs=0 "));
    assert(!atomic_load(&g_mark_store_calls) && !atomic_load(&g_warm_compile_calls));
    assert(!atomic_load(&g_cache_query_count));
    nvk_gpl_warm_stop();
    nvk_gpl_warm_enqueue_retained(&a, &b, 0, 0);
    assert(!nvk_shader_inflight() && atomic_load(&g_shader_releases) == 2);
    assert(atomic_load(&a.refs) == 1 && atomic_load(&b.refs) == 1);
    printf("PASS no_pairs: no compilation, cache measurement or marker; late release balanced\n");

    // ---- Test 1 (inflight drain): Enqueue retained shaders -> inflight tracks queued items -> stop drains & leaves inflight==0 ----
    atomic_store(&g_shader_admission, 0);
    atomic_store(&g_shader_releases, 0);
    atomic_store(&g_cache_loaded_bytes, 256 * 1024);
    atomic_store(&g_cache_live_bytes, 1024 * 1024);
    atomic_store(&g_flag_budget_kb, 0);
    atomic_store(&g_flag_workers, 2);
    atomic_store(&g_demand_pending, 1); // hold workers at demand yield so items stay queued!
    atomic_store(&g_warm_compile_sleep_us, 0);
    atomic_store(&g_warm_all_hit, 0);
    atomic_store(&g_mark_hit_ret, 0);
    atomic_store(&g_mark_store_calls, 0);

    assert(nvk_gpl_warm_start(1, NULL, NULL) == 1);
    struct nvn_gpu_shader_s vs[16], fs[16];
    for (int i = 0; i < 16; i++) {
        make_sh(&vs[i], 1, (uint8_t)i);
        make_sh(&fs[i], 2, (uint8_t)i);
        nvk_gpl_warm_enqueue_retained(&vs[i], &fs[i], 0, 0);
    }
    assert(nvk_shader_inflight() == 16);
    nvk_gpl_warm_stop();
    assert(nvk_shader_inflight() == 0);
    assert(atomic_load(&g_shader_releases) == 32);
    for (int i = 0; i < 16; i++) {
        assert(atomic_load(&vs[i].refs) == 0);
        assert(atomic_load(&fs[i].refs) == 0);
    }
    printf("PASS Test 1 (inflight & drain)\n");

    // ---- Test 2 (all-hit marker): pairs > 0 && built_tot == 0 (all cache hits) -> marker still stored! ----
    atomic_store(&g_demand_pending, 0);
    atomic_store(&g_warm_all_hit, 1);
    atomic_store(&g_mark_store_calls, 0);
    atomic_store(&g_shader_releases, 0);
    int seq = atomic_load(&g_summary_seq);
    assert(nvk_gpl_warm_start(1, NULL, NULL) == 1);
    for (int i = 0; i < 4; i++) {
        make_sh(&vs[i], 3, (uint8_t)i);
        make_sh(&fs[i], 4, (uint8_t)i);
        nvk_gpl_warm_enqueue_retained(&vs[i], &fs[i], 0, 0);
    }
    nvk_gpl_warm_seal();
    wait_workers_done(seq);
    nvk_gpl_warm_persist();
    assert(atomic_load(&g_mark_store_calls) == 1);
    nvk_gpl_warm_stop();
    assert(nvk_shader_inflight() == 0);
    printf("PASS Test 2 (built_tot==0 marker persist)\n");

    // ---- Test 3 (budget stop & demand defer): budget_stop triggers marker persist & skips budget check during demand ----
    atomic_store(&g_warm_all_hit, 0);
    atomic_store(&g_flag_budget_kb, 512); // stride=10, budget=512KB
    atomic_store(&g_cache_loaded_bytes, 256 * 1024); // under budget at start (measure=0)
    atomic_store(&g_cache_live_bytes, 256 * 1024);
    atomic_store(&g_cache_query_count, 0);
    atomic_store(&g_cache_query_while_demand, 0);
    atomic_store(&g_mark_store_calls, 0);
    seq = atomic_load(&g_summary_seq);
    assert(nvk_gpl_warm_start(1, NULL, NULL) == 1);
    // Raise live_bytes above budget mid-run so stride check triggers budget_stop
    atomic_store(&g_cache_live_bytes, 1024 * 1024);
    for (int i = 0; i < 12; i++) {
        make_sh(&vs[i], 5, (uint8_t)i);
        make_sh(&fs[i], 6, (uint8_t)i);
        nvk_gpl_warm_enqueue_retained(&vs[i], &fs[i], 0, 0);
    }
    nvk_gpl_warm_seal();
    wait_workers_done(seq);
    assert(atomic_load(&g_cache_query_while_demand) == 0);
    nvk_gpl_warm_persist();
    assert(atomic_load(&g_mark_store_calls) == 1);
    assert(summary_has("stop_reason=blob_budget"));
    assert(summary_has("budget_check_ms="));
    nvk_gpl_warm_stop();
    assert(nvk_shader_inflight() == 0);
    printf("PASS Test 3 (budget_stop marker + budget_check_ms)\n");

    // ---- Test 4 (startup budget skip): startup with before.loaded_bytes > budget (live_bytes=0 when measure=0) -> skip_reason=budget_prev ----
    atomic_store(&g_cache_loaded_bytes, 1024 * 1024);
    atomic_store(&g_cache_live_bytes, 0);
    atomic_store(&g_flag_budget_kb, 512);
    atomic_store(&g_mark_hit_ret, 0);
    pthread_mutex_lock(&g_log_mu);
    g_last_summary[0] = 0;
    pthread_mutex_unlock(&g_log_mu);
    assert(nvk_gpl_warm_start(1, NULL, NULL) == 0);
    assert(summary_has("skip_reason=budget_prev"));
    printf("PASS Test 4 (skip_reason=budget_prev)\n");

    // ---- Test 5 (rapid start-stop): Rapid start + immediate stop (50 rounds) under TSan -> 0 race / 0 UAF ----
    atomic_store(&g_flag_budget_kb, 0);
    atomic_store(&g_flag_workers, 3);
    atomic_store(&g_cache_loaded_bytes, 256 * 1024);
    atomic_store(&g_cache_live_bytes, 1024 * 1024);
    for (int r = 0; r < 50; r++) {
        assert(nvk_gpl_warm_start(1, NULL, NULL) == 1);
        make_sh(&vs[0], 9, (uint8_t)r);
        make_sh(&fs[0], 10, (uint8_t)r);
        nvk_gpl_warm_enqueue_retained(&vs[0], &fs[0], 0, 0);
        nvk_gpl_warm_stop();
        assert(nvk_shader_inflight() == 0);
    }
    printf("PASS Test 5 (50x rapid start+stop TSan)\n");

    // ---- Test 6 (canon pool): 每份恰好一次、真的多路且不超池路数、首遇一直排队也照建（不走 GPL 的整体让路，12-18 真机饿死之鉴）、poll 读数 ----
    atomic_store(&g_flag_workers, 1);     // GPL 路数开关给 1：配方池照样取大核上限
    atomic_store(&g_demand_pending, 1);   // 全程压着首遇排队：配方池照样建完
    canon_reset(2000);
    size_t done = 99;
    assert(nvk_gpl_warm_canon_poll(&done) == -1);
    seq = atomic_load(&g_summary_seq);
    assert(nvk_gpl_warm_canon(&g_canon_plan, CANON_N, NULL, NULL) == 1);
    const int workers = g_gplw->workers_max;
    assert(workers == g_gplw->cap_w && workers >= 1 && workers <= 4 && !atomic_load(&g_gplw_accepting));   // 配方池取大核上限、不看 GPL 路数开关；只建配方的池不收 GPL 成对着色器
    wait_workers_done(seq);
    assert(nvk_gpl_warm_canon_poll(&done) == 1 && done == CANON_N);
    for (int i = 0; i < CANON_N; i++) assert(atomic_load(&g_canon_seen[i]) == 1);
    assert(atomic_load(&g_canon_peak) <= workers && (workers == 1 || atomic_load(&g_canon_peak) >= 2));
    assert(atomic_load(&g_canon_while_demand) == CANON_N);
    atomic_store(&g_demand_pending, 0);
    assert(summary_has("src=canon") && summary_has("canon=64/64") && summary_has("skip_reason=none"));
    nvk_gpl_warm_stop();
    assert(nvk_gpl_warm_canon_poll(&done) == -1 && !nvk_shader_inflight());
    printf("PASS Test 6 (canon pool: workers=%d peak=%d built=%d each once, built through demand)\n",
           workers, atomic_load(&g_canon_peak), atomic_load(&g_canon_built));

    // ---- Test 7 (canon stop): 停局返回时没有一份在建，之后也不再建 ----
    canon_reset(5000);
    assert(nvk_gpl_warm_canon(&g_canon_plan, CANON_N, NULL, NULL) == 1);
    for (int i = 0; i < 2000 && atomic_load(&g_canon_built) < 3; i++) usleep(1000);
    assert(nvk_gpl_warm_canon_poll(&done) == 0 && done >= 3 && done < CANON_N);   // 还在建：未闲
    nvk_gpl_warm_stop();
    atomic_store(&g_canon_stopped, 1);
    assert(!atomic_load(&g_canon_inflight));
    const int at_stop = atomic_load(&g_canon_built);
    usleep(30000);
    assert(atomic_load(&g_canon_built) == at_stop && at_stop < CANON_N && !atomic_load(&g_canon_after_stop));
    assert(!nvk_shader_inflight());
    printf("PASS Test 7 (canon stop: built=%d of %d, none in flight after stop)\n", at_stop, CANON_N);

    // ---- Test 8 (GPL pool present): 已有池时配方不交，响亮报，GPL 池不受影响 ----
    canon_reset(0);
    assert(nvk_gpl_warm_start(1, NULL, NULL) == 1);
    struct gpl_warm_state *gp = g_gplw;
    assert(nvk_gpl_warm_canon(&g_canon_plan, CANON_N, NULL, NULL) == 0 && g_gplw == gp && atomic_load(&g_canon_refused) == 1);
    nvk_gpl_warm_stop();
    assert(!atomic_load(&g_canon_built) && !nvk_shader_inflight());
    printf("PASS Test 8 (canon refused while a GPL pool exists)\n");
    return 0;
}
