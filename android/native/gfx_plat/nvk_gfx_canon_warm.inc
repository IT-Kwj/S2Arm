// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors

// Recipes from all installed tables share the same VS/FS identity.
struct canon_pair {
    uint8_t key[2][8];
    uint32_t late_first, late_last;
    uint32_t first, last;   // Recipes are linked by one-based indices.
};
struct canon_recipe {
    struct canon_recipe_hint hint;
    uint32_t next;
};
struct canon_recipe_key {
    uint32_t pair;
    uint16_t inst_locs;
    uint8_t active, nan_guard;
    uint8_t blend_fmt[8];
    uint64_t blend[8];
};
enum canon_result {
    CANON_COMPILED, CANON_MISSING, CANON_REFLECTION, CANON_INTERFACE, CANON_UNSUPPORTED,
    CANON_STOPPED, CANON_FAILED, CANON_RESULTS,
    CANON_DEFERRED,   // 大配方让开（canon_heavy_gate）：不计结果，这一次调用改取别的一份
};
struct canon_late {
    struct canon_recipe *recipes;
    size_t count, no_depth;
    _Atomic size_t compiled, unsupported, failed, stopped, pair_unavailable;
    size_t budget_time, cache_full, active;   // Protected by canon_late_mu until workers join.
    uint64_t start, wall_ns;
    int timed_out;
    enum { LATE_ABSENT, LATE_VALID, LATE_INVALID } status;
};
struct nvk_gfx_warm_plan {
    struct canon_late late;
    struct s2a_libpack *lp;
    struct s2a_direct_compile_context pc;
    struct nvk_driver_cache_status before;
    struct canon_pair *pairs;
    struct canon_recipe *recipes;
    size_t count, capacity, recipe_count, recipe_capacity, bad_rows, source_errors;
    size_t rows[CANON_ROW_COUNT], pairs_only, inst_recipes, blend_recipes, zero_rt_recipes;
    size_t drop_unwritten;
    int dcc;
    int (*stopping)(void *);
    void *user;
    _Atomic size_t results[CANON_RESULTS];
    _Atomic size_t zremap, nan_guard, nan_failed;
    _Atomic size_t recipe_built, recipe_unsupported, recipe_failed;
    uint64_t start, generation;
    uint8_t mark[32];
    char mark_dir[512];
    int finished, complete, requested;
    int keys_owner;        // 本计划装了常驻键表：建的顺序按程序创建信号排（canon_pick）
    size_t seq, hinted;    // 按键序走到哪了；按信号提前建了几份
    uint8_t (*seen_keys)[2][8];   // 随包种子表 pso_manifest.tsv 里各行的（VS，FS），按行序 = 各局真跑的首用序（种子表本来就按首用序写、不排序）
    size_t nseen, seen_cap;
    uint32_t *order;       // 上面这串在规范表中的序号（去重、按首用序）：栈空时按它建，不再按键序
    size_t norder, order_at, ordered;   // 份数；取到第几份；按首用序建了几份
    size_t order_done;     // canon_pick 第一步扫「首用序 ∩ 程序已建」的起点：它之前的份都已建（只跳过建过的，没收到信号的不跳）
    // 大配方同时只建一份（canon_heavy_gate）：让开的份数在 deferred 里（canon_pick_mu 下），状态记 3；槽空时先取它们
    uint32_t *deferred;
    size_t ndeferred, deferrals;
    _Atomic int heavy_busy;
    _Atomic size_t size_n[4];      // 程序大小分档（<1、1–2、2–4、≥4 MiB）的份数与墙钟毫秒：收尾一行读数
    _Atomic uint64_t size_ms[4];
    // 实测耗时表（canon_cost_*）：每份上次冷建实测的墙钟毫秒（0 = 没测过）；判大配方先看它，没测过才按程序大小
    uint32_t *cost_ms;
    char cost_path[600];
    size_t cost_rows, cost_known;
    _Atomic size_t heavy_by_cost, heavy_by_size, light_by_cost;   // 收尾读数：按实测判大 / 按大小判大 / 程序大但实测快没限
};

static int canon_stopping(const struct nvk_gfx_warm_plan *plan) {
    return shader_stopped() || (plan->stopping && plan->stopping(plan->user));
}

static int canon_pair_row(const char *row, size_t length, uint8_t key[2][8]) {
    if (!length || row[0] == '#') return 0;
    if (length < 33 || (row[16] != '\t' && row[16] != ' ')) return -1;
    size_t next = 16;
    while (next < length && (row[next] == '\t' || row[next] == ' ')) ++next;
    return length == next + 16 && canon_unhex(row, key[0], 8) &&
           canon_unhex(row + next, key[1], 8) ? 1 : -1;
}

static int canon_pairs_open(const char *root, const char *file, int optional) {
    char path[PATH_MAX];
    const int n = snprintf(path, sizeof path, "%s/shaders/direct/%s", root, file);
    if (n < 0 || (size_t)n >= sizeof path) { errno = ENAMETOOLONG; return -1; }
    return optional ? s2a_installed_seed_open_optional(path) : s2a_installed_seed_open(path);
}

static uint32_t canon_pair_add(struct nvk_gfx_warm_plan *p, nvn_hmap *map, uint8_t key[2][8]) {
    uint32_t pair = (uint32_t)(uintptr_t)nvn_hm_get(map, key);
    if (pair) return pair;
    if (p->count == p->capacity) {
        const size_t capacity = p->capacity ? p->capacity * 2 : 256;
        struct canon_pair *next = realloc(p->pairs, capacity * sizeof *next);
        if (!next) return 0;
        p->pairs = next;
        p->capacity = capacity;
    }
    struct canon_pair *next = &p->pairs[p->count++];
    *next = (struct canon_pair){0};
    memcpy(next->key, key, sizeof next->key);
    pair = (uint32_t)p->count;
    nvn_hm_put(map, key, (void *)(uintptr_t)pair);
    return pair;
}

static uint16_t canon_vertex_mask(struct s2a_libpack *lp, nvn_hmap *map, const uint8_t key[8]) {
    uintptr_t cached = (uintptr_t)nvn_hm_get(map, key);
    if (cached) return (uint16_t)(cached - 1);
    struct canon_io io = {0};
    uint8_t *module = NULL;
    size_t bytes = 0;
    uint16_t mask = UINT16_MAX;
    if (s2a_libpack_get_base_spirv(lp, key, &module, &bytes) == S2A_LIBPACK_HIT) {
        const struct fd_stage stage = {.spirv = module, .spirv_bytes = bytes};
        if (canon_spirv_io(&stage, 0, &io)) {
            mask = 0;
            for (unsigned i = 0; i < 16; ++i)
                if (io.in[i].scalar) mask |= 1u << i;
        }
    }
    free(module);
    nvn_hm_put(map, key, (void *)(uintptr_t)(mask + 1u));
    return mask;
}

static void canon_blend_key(struct canon_recipe_key *key, const struct canon_recipe_hint *hint) {
    const unsigned active = canon_active_slots(hint);
    key->active = active;
    for (unsigned i = 0; i < 8; ++i) {
        if (!(hint->blend_en & active & (1u << i))) continue;
        const blend_st *b = &hint->blend[i];
        key->blend_fmt[i] = hint->cfmt[i];
        key->blend[i] = b->src_rgb | (uint64_t)b->dst_rgb << 7 | (uint64_t)b->src_a << 14 |
                       (uint64_t)b->dst_a << 21 | (uint64_t)b->eq_rgb << 28 | (uint64_t)b->eq_a << 31;
    }
}

// 单份分段（本线程）：取程序（包内程序 / 现翻）、搭描述（build_graphics）、建管线（含晚深度变体与 NaN 护栏）的墙钟，与程序字节数
static _Thread_local uint64_t t_canon_fetch_ns, t_canon_build_ns, t_canon_vk_ns, t_canon_bytes;
static nvn_gpu_rc canon_vk_pipeline(const nvn_gpu_pipe_desc *desc, int require_nan_guard) {
    const uint64_t t0 = now_ns();
    const nvn_gpu_rc r = nvn_gpu_vk_gfx_warm_pipeline(desc, require_nan_guard, NULL);
    t_canon_vk_ns += now_ns() - t0;
    return r;
}
#include "nvk_gfx_canon_late.inc"

static int canon_recipe_add(struct nvk_gfx_warm_plan *p, nvn_hmap *map, uint32_t pair,
                            const struct canon_recipe_hint *hint) {
    struct canon_recipe_key key;
    memset(&key, 0, sizeof key);
    key.pair = pair;
    const unsigned active = canon_active_slots(hint);
    if (p->dcc) {
        key.inst_locs = hint->inst_locs;
        key.nan_guard = canon_nan_guard_slots(hint);
    } else {
        canon_blend_key(&key, hint);
    }
    if (nvn_hm_get(map, &key)) return 0;
    if (p->recipe_count == p->recipe_capacity) {
        const size_t capacity = p->recipe_capacity ? p->recipe_capacity * 2 : 256;
        struct canon_recipe *next = realloc(p->recipes, capacity * sizeof *next);
        if (!next) return -1;
        p->recipes = next;
        p->recipe_capacity = capacity;
    }
    p->recipes[p->recipe_count++] = (struct canon_recipe){.hint = *hint};
    const uint32_t index = (uint32_t)p->recipe_count;
    struct canon_pair *group = &p->pairs[pair - 1];
    if (group->last) p->recipes[group->last - 1].next = index;
    else group->first = index;
    group->last = index;
    nvn_hm_put(map, &key, (void *)(uintptr_t)index);
    p->inst_recipes += hint->inst_locs != 0;
    p->blend_recipes += (hint->blend_en & active) != 0;
    p->zero_rt_recipes += !active;
    return 1;
}

static int canon_drop_unwritten(struct canon_recipe_hint *hint) {
    int changed = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if (!hint->cfmt[i] || (hint->chmask >> (4 * i) & 15u)) continue;
        hint->cfmt[i] = 0;
        hint->blend_en &= (uint8_t)~(1u << i);
        hint->blend[i] = (blend_st){0};
        changed = 1;
    }
    return changed;
}

// 种子表每行的（VS，FS）按行序记下（首用序）：装表后排成建的先后（canon_order_build）
static int canon_seen_add(struct nvk_gfx_warm_plan *p, uint8_t key[2][8]) {
    if (p->nseen == p->seen_cap) {
        const size_t cap = p->seen_cap ? 2 * p->seen_cap : 256;
        uint8_t (*keys)[2][8] = realloc(p->seen_keys, cap * sizeof *keys);
        if (!keys) return 0;
        p->seen_keys = keys;
        p->seen_cap = cap;
    }
    memcpy(p->seen_keys[p->nseen++], key, sizeof *p->seen_keys);
    return 1;
}
static int canon_pairs_read(struct nvk_gfx_warm_plan *p, int fd, int manifest, nvn_hmap *pairs) {
    const size_t limit = manifest ? 128u << 20 : 16u << 20;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size > (off_t)limit) { close(fd); return 0; }
    FILE *f = fdopen(fd, "r");
    if (!f) { close(fd); return 0; }
    nvn_hmap recipes, vertex_masks;
    nvn_hm_init(&recipes, sizeof(struct canon_recipe_key));
    nvn_hm_init(&vertex_masks, 8);
    char *row = NULL;
    size_t row_cap = 0, consumed = 0;
    ssize_t len;
    int ok = 1;
    while (!canon_stopping(p) && (len = getline(&row, &row_cap, f)) >= 0) {
        consumed += len;
        if (consumed > limit) { ok = 0; break; }
        while (len && (row[len - 1] == '\r' || row[len - 1] == '\n' ||
                       (!manifest && (row[len - 1] == ' ' || row[len - 1] == '\t')))) --len;
        uint8_t key[2][8];
        struct canon_recipe_hint hint;
        if (!manifest) {
            const int parsed = canon_pair_row(row, (size_t)len, key);
            if (parsed < 0) p->bad_rows++;
            if (parsed <= 0) continue;
        } else {
            const enum canon_row result = canon_recipe_row(row, (size_t)len, key, &hint);
            p->rows[result]++;
            if (result == CANON_ROW_IGNORE || result == CANON_ROW_MALFORMED || result == CANON_ROW_VS_ONLY) continue;
            if (result != CANON_ROW_RECIPE) {
                if (!canon_pair_add(p, pairs, key) || !canon_seen_add(p, key)) { ok = 0; break; }
                continue;
            }
        }
        const uint32_t pair = canon_pair_add(p, pairs, key);
        if (!pair) { ok = 0; break; }
        if (!manifest) continue;
        if (!canon_seen_add(p, key)) { ok = 0; break; }
        if (hint.inst_locs) hint.inst_locs &= canon_vertex_mask(p->lp, &vertex_masks, key[0]);
        if (canon_recipe_add(p, &recipes, pair, &hint) < 0) { ok = 0; break; }
        if (!p->dcc && canon_drop_unwritten(&hint)) {
            const int added = canon_recipe_add(p, &recipes, pair, &hint);
            if (added < 0) { ok = 0; break; }
            p->drop_unwritten += added;
        }
    }
    ok = ok && feof(f) && !ferror(f) && !canon_stopping(p);
    free(recipes.slots);
    free(vertex_masks.slots);
    free(row);
    fclose(f);
    return ok;
}

static int canon_pair_compare(const void *a, const void *b) {
    const struct canon_pair *pa = a, *pb = b;
    return memcmp(pa->key, pb->key, sizeof pa->key);
}

static void canon_stats(const struct nvk_gfx_warm_plan *p, size_t after, int measured) {
    size_t r[CANON_RESULTS];
    for (unsigned i = 0; i < CANON_RESULTS; ++i) r[i] = atomic_load(&p->results[i]);
    size_t attempted = 0;
    for (unsigned i = 0; i < CANON_RESULTS; ++i) attempted += r[i];
    const size_t validated = r[CANON_COMPILED] + r[CANON_UNSUPPORTED] + r[CANON_FAILED];
    size_t fallback = 0;
    for (unsigned i = CANON_ROW_PASS_FLAGS; i < CANON_ROW_COUNT; ++i) fallback += p->rows[i];
    const size_t seen = fallback + p->rows[CANON_ROW_RECIPE] + p->rows[CANON_ROW_MALFORMED] + p->rows[CANON_ROW_VS_ONLY];
    char log[1536];
    snprintf(log, sizeof log,
             "libpack_gfx_canon warm candidates=%zu validated=%zu compiled=%zu skipped_keys=%zu skipped_missing=%zu "
             "skipped_stage_or_reflection=%zu skipped_interface=%zu skipped_unsupported=%zu skipped_stop=%zu pending=%zu "
             "failed=%zu compiled_nan_guard=%zu zremap=%zu nan_guard_failed=%zu wall_ms=%.1f plc_before=%zu plc_after=%zu plc_measured=%d "
             "r_rows_seen=%zu r_rows_kept=%zu r_rows_fallback=%zu pairs_only=%zu inst_recipes=%zu blend_recipes=%zu "
             "zero_rt_recipes=%zu unique_recipes=%zu drop_unwritten=%zu r_compiled=%zu r_unsupported=%zu r_failed=%zu "
             "r_malformed=%zu skipped_vs_only=%zu r_pass_flags=%zu r_adv_blend=%zu r_src1=%zu r_bad_blend=%zu "
             "r_format_class=%zu r_unmapped=%zu source_errors=%zu",
             p->count, validated, r[CANON_COMPILED], p->bad_rows, r[CANON_MISSING], r[CANON_REFLECTION],
             r[CANON_INTERFACE], r[CANON_UNSUPPORTED], r[CANON_STOPPED], p->count - attempted, r[CANON_FAILED],
             atomic_load(&p->nan_guard), atomic_load(&p->zremap), atomic_load(&p->nan_failed),
             (double)(now_ns() - p->start) / 1e6, p->before.live_bytes, after, measured, seen,
             p->rows[CANON_ROW_RECIPE], fallback, p->pairs_only, p->inst_recipes, p->blend_recipes,
             p->zero_rt_recipes, p->recipe_count, p->drop_unwritten, atomic_load(&p->recipe_built),
             atomic_load(&p->recipe_unsupported), atomic_load(&p->recipe_failed), p->rows[CANON_ROW_MALFORMED],
             p->rows[CANON_ROW_VS_ONLY], p->rows[CANON_ROW_PASS_FLAGS], p->rows[CANON_ROW_ADV_BLEND],
             p->rows[CANON_ROW_SRC1], p->rows[CANON_ROW_BAD_BLEND], p->rows[CANON_ROW_FORMAT_CLASS],
             p->rows[CANON_ROW_UNMAPPED], p->source_errors);
    if (p->late.count || p->late.no_depth) {
        const struct canon_late *l = &p->late;
        size_t used = strlen(log);
        snprintf(log + used, sizeof log - used, " late_candidates=%zu late_compiled=%zu late_unsupported=%zu "
                 "late_failed=%zu late_stopped=%zu late_budget_time=%zu late_cache_full=%zu "
                 "late_pair_unavailable=%zu late_wall_ms=%.1f late_no_depth=%zu",
                 l->count, atomic_load(&l->compiled), atomic_load(&l->unsupported), atomic_load(&l->failed),
                 atomic_load(&l->stopped), l->budget_time, l->cache_full, atomic_load(&l->pair_unavailable),
                 (double)l->wall_ns / 1e6, l->no_depth);
    }
    nvn_plat_log(NVN_PLAT_LOG_INFO, "warm", log);
}

void nvk_gfx_warm_end(struct nvk_gfx_warm_plan *plan) {
    if (!plan) return;
    if (plan->count && !plan->finished) {
        if (plan->late.count && canon_stopping(plan)) plan->late.stopped += canon_late_remaining(&plan->late);
        canon_stats(plan, 0, 0);
    }
    free(plan->late.recipes);
    free(plan->order);
    free(plan->seen_keys);
    s2a_libpack_close(plan->lp);
    free(plan->recipes);
    free(plan->pairs);
    free(plan->deferred);
    free(plan->cost_ms);
    free(plan);
}

// 首遇建管线读数（后端 vkCreate 慢于 100 毫秒那一行）：查这条绘制的 VS/FS 在不在规范预热表里、表里第几份、这份建了没有、程序创建信号来了多久。
//   键表在第一次排好序后常驻一份只读副本（每份 16 字节，2.7 万份约 430 KB），不随计划释放：后端任何时刻查都不碰已释放的计划
static uint8_t (*g_canon_keys)[2][8];
static _Atomic size_t g_canon_nkeys, g_canon_next;
// 规范配方单份建慢的读数门槛与在建份数（nvk_gfx_warm_build）
#define CANON_SLOW_MS 2000u
static _Atomic int g_canon_inflight;
static uint64_t canon_thread_cpu_ns(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int canon_key_compare(const void *a, const void *b) { return memcmp(a, b, sizeof(uint8_t[2][8])); }
static size_t canon_key_find(const uint8_t vs[8], const uint8_t fs[8], size_t n) {   // 返回序号；n = 不在表里
    uint8_t want[2][8];
    memcpy(want[0], vs, 8);
    memcpy(want[1], fs, 8);
    const uint8_t (*hit)[2][8] = bsearch(want, g_canon_keys, n, sizeof *g_canon_keys, canon_key_compare);
    return hit ? (size_t)(hit - (const uint8_t (*)[2][8])g_canon_keys) : n;
}

// 按程序创建提前建（12-16 长局读数：82 条首遇慢建 82 条都在规范表里、都排在预热跑到的位置之后；预热按键序一局只跑到 2%）。
//   游戏建一个程序（ProgramSetShaders）就说明它的阶段组合快要画了：把这些阶段两两成对在表里查，查到的序号压栈，
//   同一份只压一次（首次信号时刻非 0 即已压过）。取的先后见 canon_pick：信号只当「游戏确实建了这个程序」的过滤，先后按种子首用序；
//   不在种子序里的有信号份按信号到达先后取（先进先出）。12-19 vivo 冷局：408 条首遇慢建 400 条的程序都在进程起后 20–60 秒的加载阶段
//   一次性建好，真正用到散在 17–339 秒；原先「栈顶先取」等于在几千份里倒序乱挑，种子首用序（真跑的先后）一局只用上 102 份。
//   表还没装好（清单预热没做完）时来的信号先按原键存着，装表时按到达顺序压栈。
//   每份的状态：0 没建、1 在建、2 建完；探针按它报「已建 / 在建 / 还没建」，不再按序号和进度比（顺序不再是键序）。
static pthread_mutex_t g_hint_mu = PTHREAD_MUTEX_INITIALIZER;
enum hint_phase { HINT_COLLECT, HINT_INSTALLED, HINT_CLOSED };
static _Atomic enum hint_phase g_hint_phase = HINT_COLLECT;
// 提示只影响选序。装表前最多存 4096 个有向键对（含两个方向），保留首次到达时刻。
// 槽号加一，0 为空。满载时索引占用率至多 1/2，溢出不触发无表编译。
enum { HINT_LIMIT = 4096 };
static struct hint_buffer {
    struct { uint8_t pair[2][8]; uint64_t ms; } entries[HINT_LIMIT];
    uint16_t index[2 * HINT_LIMIT];
} *g_hint_raw;
static size_t g_hint_raw_n;
static uint32_t *g_hint_stack;
static size_t g_hint_top, g_hint_head;   // 已压几份；先进先出读到第几份
static _Atomic uint64_t *g_canon_hint_ms;   // 每份首次收到程序创建信号的时刻（单调钟毫秒）；0 = 没收到
static _Atomic uint8_t *g_canon_state;
static void hint_clear_locked(void) {
    free(g_hint_raw);
    g_hint_raw = NULL;
    g_hint_raw_n = 0;
}
void nvk_gfx_hints_open(void) {
    pthread_mutex_lock(&g_hint_mu);
    if (!g_canon_keys) atomic_store_explicit(&g_hint_phase, HINT_COLLECT, memory_order_release);
    pthread_mutex_unlock(&g_hint_mu);
}
void nvk_gfx_hints_close(void) {
    pthread_mutex_lock(&g_hint_mu);
    atomic_store_explicit(&g_hint_phase, HINT_CLOSED, memory_order_release);
    hint_clear_locked();
    pthread_mutex_unlock(&g_hint_mu);
}
void nvk_gfx_hints_release(void) {
    // 预热线程在池退出后调用。慢管线读数仍可并发查询，和这里在同一把锁下访问表。
    pthread_mutex_lock(&g_hint_mu);
    atomic_store_explicit(&g_hint_phase, HINT_CLOSED, memory_order_release);
    hint_clear_locked();
    atomic_store(&g_canon_nkeys, 0);
    atomic_store(&g_canon_next, 0);
    free(g_canon_keys); g_canon_keys = NULL;
    free(g_hint_stack); g_hint_stack = NULL;
    free(g_canon_hint_ms); g_canon_hint_ms = NULL;
    free(g_canon_state); g_canon_state = NULL;
    g_hint_top = g_hint_head = 0;
    pthread_mutex_unlock(&g_hint_mu);
}
static void hint_collect_locked(const uint8_t a[8], const uint8_t b[8], uint64_t ms) {
    if (g_hint_raw_n == HINT_LIMIT) return;
    if (!g_hint_raw) {
        g_hint_raw = calloc(1, sizeof *g_hint_raw);
        if (!g_hint_raw) return;
    }
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < 8; i++) h = (h ^ a[i]) * 16777619u;
    for (unsigned i = 0; i < 8; i++) h = (h ^ b[i]) * 16777619u;
    for (;;) {
        uint16_t *slot = &g_hint_raw->index[h++ % (2 * HINT_LIMIT)];
        if (!*slot) {
            const size_t at = g_hint_raw_n++;
            memcpy(g_hint_raw->entries[at].pair[0], a, 8);
            memcpy(g_hint_raw->entries[at].pair[1], b, 8);
            g_hint_raw->entries[at].ms = ms;
            *slot = (uint16_t)(at + 1);
            return;
        }
        const uint8_t (*pair)[8] = g_hint_raw->entries[*slot - 1].pair;
        if (!memcmp(pair[0], a, 8) && !memcmp(pair[1], b, 8)) return;
    }
}
static void canon_hint_push_locked(size_t index, uint64_t ms) {
    uint64_t none = 0;
    if (atomic_compare_exchange_strong_explicit(&g_canon_hint_ms[index], &none, ms, memory_order_relaxed, memory_order_relaxed))
        g_hint_stack[g_hint_top++] = (uint32_t)index;   // 每份最多压一次，栈容量 = 表份数，不会溢出
}
void nvk_gfx_canon_hint(const uint8_t (*keys)[8], int n) {
    if (n < 2 || atomic_load_explicit(&g_hint_phase, memory_order_acquire) == HINT_CLOSED) return;
    static const uint8_t zero[8];
    const uint64_t ms = now_ns() / 1000000u + 1;   // 单调钟毫秒 + 1：0 留给「没收到」
    pthread_mutex_lock(&g_hint_mu);
    if (atomic_load_explicit(&g_hint_phase, memory_order_relaxed) == HINT_CLOSED) {
        pthread_mutex_unlock(&g_hint_mu);
        return;
    }
    const size_t nk = atomic_load_explicit(&g_canon_nkeys, memory_order_relaxed);
    for (int i = 0; i < n; ++i) {
        if (!memcmp(keys[i], zero, 8)) continue;
        for (int j = 0; j < n; ++j) {
            if (j == i || !memcmp(keys[j], zero, 8)) continue;   // 阶段序与 VS/FS 无关：两个方向都查，表里只有真 VS→FS 那个方向
            if (nk) {
                const size_t index = canon_key_find(keys[i], keys[j], nk);
                if (index < nk) canon_hint_push_locked(index, ms);
                continue;
            }
            hint_collect_locked(keys[i], keys[j], ms);
        }
    }
    pthread_mutex_unlock(&g_hint_mu);
}
// 装表（第一次 begin 排好序后）：键表、每份状态、信号时刻、栈一起分配，表装好前攒下的原键按到达顺序压栈。返回 1 = 装上了
static int canon_install_keys(const struct nvk_gfx_warm_plan *p) {
    if (atomic_load_explicit(&g_canon_nkeys, memory_order_relaxed)) return 0;
    uint8_t (*keys)[2][8] = malloc(p->count * sizeof *keys);
    _Atomic uint64_t *hint_ms = calloc(p->count, sizeof *hint_ms);
    _Atomic uint8_t *state = calloc(p->count, sizeof *state);
    uint32_t *stack = malloc(p->count * sizeof *stack);
    if (!keys || !hint_ms || !state || !stack) { free(keys); free(hint_ms); free(state); free(stack); return 0; }
    for (size_t i = 0; i < p->count; ++i) memcpy(keys[i], p->pairs[i].key, sizeof keys[i]);
    pthread_mutex_lock(&g_hint_mu);
    if (atomic_load(&g_hint_phase) != HINT_COLLECT) {
        pthread_mutex_unlock(&g_hint_mu);
        free(keys); free(hint_ms); free(state); free(stack);
        return 0;
    }
    g_canon_keys = keys;
    g_canon_hint_ms = hint_ms;
    g_canon_state = state;
    g_hint_stack = stack;
    for (size_t r = 0; r < g_hint_raw_n; ++r) {
        const uint8_t (*pair)[8] = g_hint_raw->entries[r].pair;
        const size_t index = canon_key_find(pair[0], pair[1], p->count);
        if (index < p->count) canon_hint_push_locked(index, g_hint_raw->entries[r].ms);
    }
    hint_clear_locked();
    atomic_store_explicit(&g_hint_phase, HINT_INSTALLED, memory_order_release);
    atomic_store_explicit(&g_canon_nkeys, p->count, memory_order_release);
    pthread_mutex_unlock(&g_hint_mu);
    return 1;
}
// 这一次建哪一份（装表的计划）：
//   ① 种子表首用序里、已收到程序创建信号、还没建的第一份（*hinted = 3）：游戏确实建了这个程序，历史上又最先用到；
//   ② 种子表首用序的下一份没建的（*hinted = 2）：没收到信号的也按真跑先后建（预热起步时游戏还没建程序，靠它开头）；
//   ③ 不在种子序里、收到信号的，按信号到达先后（*hinted = 1）；
//   都取完才用调用方给的序号（键序），那份已提前建过就往后找第一份没建的。
//   ① 不消耗没收到信号的份（它们留给 ②，信号晚到的照样被 ① 取到）：只把起点挪过已建的，每次从起点往后扫，扫的总量 ≤ 份数 × 取份次数。
//   每次调用都取一份没建过的：调用次数 = 份数时每份恰好建一次（完成判据「试过 = 份数」不变）。不是装表的计划（同进程第二个计划）照旧按给的序号
// 规范预热在并行预热池里多路建（nvk_gpl_warm.inc 的工作线程）：取下一份的游标（order_at / seq）和提前建计数只在这把锁下动，
//   两路不会取到同一份（状态 0 → 1 也在锁里）；建本身（canon_compile）不持锁
static pthread_mutex_t canon_pick_mu = PTHREAD_MUTEX_INITIALIZER;
static size_t canon_pick(struct nvk_gfx_warm_plan *p, size_t index, int *hinted, int *may_defer) {
    *hinted = 0;
    *may_defer = p->keys_owner;
    if (!p->keys_owner) return index;
    size_t pick = p->count;
    if (p->ndeferred && !atomic_load_explicit(&p->heavy_busy, memory_order_acquire))
        pick = p->deferred[--p->ndeferred];   // 大配方槽空着：先建让开过的（取来的程序再判一次，别路抢先占了就再让）
    pthread_mutex_lock(&g_hint_mu);
    while (p->order_done < p->norder && atomic_load_explicit(&g_canon_state[p->order[p->order_done]], memory_order_relaxed)) ++p->order_done;
    for (size_t k = p->order_done; pick == p->count && k < p->norder; ++k) {
        const uint32_t i = p->order[k];
        if (!atomic_load_explicit(&g_canon_state[i], memory_order_relaxed) && atomic_load_explicit(&g_canon_hint_ms[i], memory_order_relaxed)) {
            pick = i;
            *hinted = 3;
        }
    }
    while (pick == p->count && p->order_at < p->norder) {
        const uint32_t i = p->order[p->order_at++];
        if (!atomic_load_explicit(&g_canon_state[i], memory_order_relaxed)) { pick = i; *hinted = 2; }
    }
    while (pick == p->count && g_hint_head < g_hint_top) {
        const uint32_t i = g_hint_stack[g_hint_head++];
        if (!atomic_load_explicit(&g_canon_state[i], memory_order_relaxed)) { pick = i; *hinted = 1; }
    }
    pthread_mutex_unlock(&g_hint_mu);
    if (pick == p->count) {
        if (!atomic_load_explicit(&g_canon_state[index], memory_order_relaxed)) pick = index;
        else {
            while (p->seq < p->count && atomic_load_explicit(&g_canon_state[p->seq], memory_order_relaxed)) ++p->seq;
            if (p->seq < p->count) pick = p->seq;
            else if (p->ndeferred) { pick = p->deferred[--p->ndeferred]; *may_defer = 0; }   // 只剩让开过的大配方：这次等槽，不再让
            else pick = index;
        }
    }
    atomic_store_explicit(&g_canon_state[pick], 1, memory_order_relaxed);
    return pick;
}
// 返回 1 = 在表里（*index 表里第几份、*built 预热已建几份、*state 0 没建 / 1 在建 / 2 建完、*hint_age_ms 程序创建信号到现在多少毫秒，没收到为 -1）；
//   0 = 不在；-1 = 本局没有规范预热表
int nvk_gfx_canon_pair_where(const uint8_t vs[8], const uint8_t fs[8], size_t *index, size_t *built, int *state, int64_t *hint_age_ms) {
    pthread_mutex_lock(&g_hint_mu);
    const size_t n = atomic_load_explicit(&g_canon_nkeys, memory_order_acquire);
    *built = atomic_load_explicit(&g_canon_next, memory_order_relaxed);
    *state = 0;
    *hint_age_ms = -1;
    if (!n) { pthread_mutex_unlock(&g_hint_mu); return -1; }
    const size_t at = canon_key_find(vs, fs, n);
    if (at == n) { pthread_mutex_unlock(&g_hint_mu); return 0; }
    *index = at;
    *state = atomic_load_explicit(&g_canon_state[at], memory_order_relaxed);
    if (*state == 3) *state = 0;   // 让开排队的大配方：还没建
    const uint64_t ms = atomic_load_explicit(&g_canon_hint_ms[at], memory_order_relaxed);
    pthread_mutex_unlock(&g_hint_mu);
    if (ms) *hint_age_ms = (int64_t)(now_ns() / 1000000u + 1 - ms);
    return 1;
}
// 按首用序建（不依赖提前量的一层）：随包种子表 pso_manifest.tsv 本来就按各局真跑的首用序写（pso_seed.py：按来源先后、各自行序去重，不排序），
//   规范表读它时按键排了序、丢了这个先后，一局只按键序跑到 2%（12-16 长局：82 条首遇慢建全在规范表里、都在预热跑到的位置之后；
//   拿那几局首遇慢建的 100 对去核出包种子来源，98 对本来就在里面）。这里把种子表的行序映射成规范表序号，栈空时按它建。
//   不另加表：先后只取种子表已有的游戏侧阶段键与行序，不存翻译器产物；重复对只取第一次
static void canon_order_build(struct nvk_gfx_warm_plan *p) {
    uint8_t *seen = calloc(p->count ? p->count : 1, 1);
    if (!seen || !(p->order = malloc((p->count ? p->count : 1) * sizeof *p->order))) { free(seen); return; }
    for (size_t r = 0; r < p->nseen; ++r) {
        const size_t i = canon_key_find(p->seen_keys[r][0], p->seen_keys[r][1], p->count);
        if (i < p->count && !seen[i]) { seen[i] = 1; p->order[p->norder++] = (uint32_t)i; }
    }
    free(seen);
    free(p->seen_keys);   // 映射完就不再要原键
    p->seen_keys = NULL;
    p->seen_cap = 0;
    char b[160];
    snprintf(b, sizeof b, "规范预热按种子表首用序：%zu 行，排上 %zu 份", p->nseen, p->norder);
    nvn_plat_log(NVN_PLAT_LOG_INFO, "warm", b);
}
// 实测耗时表：大配方的判据先看「这一份上次冷建实测花了多久」，没测过才退回程序大小（大小只是代理：同样大的程序驱动建法不同、
//   换驱动后也会变）。存在本款可写状态目录（同规范预热完成标记，S2A_DIRECT_CACHE_DIR/libpack-gfx-canon），每行「VS 键 FS 键 毫秒」，
//   只记 ≥ CANON_SLOW_MS 的（一局十来份），同一份取多局里最大的一次（驱动缓存命中那局快，不能把冷建的代价冲掉）。
//   预热完成标记命中时整段规范预热跳过、表不读不写：用到它的只有冷局（驱动缓存失效），正是要防 4 路一起卡住的时候
#define CANON_COST_FILE "canon-cost-v1.tsv"
static pthread_mutex_t canon_cost_mu = PTHREAD_MUTEX_INITIALIZER;
static size_t canon_pair_find(const struct nvk_gfx_warm_plan *p, const uint8_t key[2][8]) {
    struct canon_pair want;
    memcpy(want.key, key, sizeof want.key);
    const struct canon_pair *hit = bsearch(&want, p->pairs, p->count, sizeof *p->pairs, canon_pair_compare);
    return hit ? (size_t)(hit - p->pairs) : p->count;
}
static void canon_cost_load(struct nvk_gfx_warm_plan *p) {
    const char *state = getenv("S2A_DIRECT_CACHE_DIR");
    if (!state || !state[0] || !p->count) return;
    const int n = snprintf(p->cost_path, sizeof p->cost_path, "%s/libpack-gfx-canon/" CANON_COST_FILE, state);
    if (n < 0 || (size_t)n >= sizeof p->cost_path || !(p->cost_ms = calloc(p->count, sizeof *p->cost_ms))) {
        p->cost_path[0] = 0;
        return;
    }
    FILE *f = fopen(p->cost_path, "re");
    if (!f) return;
    char row[96];
    while (fgets(row, sizeof row, f)) {
        uint8_t key[2][8];
        unsigned long ms = 0;
        char *end = NULL;
        ++p->cost_rows;
        if (strlen(row) < 35 || row[16] != '\t' || row[33] != '\t' || !canon_unhex(row, key[0], 8) ||
            !canon_unhex(row + 17, key[1], 8))
            continue;
        ms = strtoul(row + 34, &end, 10);
        if (end == row + 34 || !ms || ms > UINT32_MAX) continue;
        const size_t i = canon_pair_find(p, (const uint8_t (*)[8])key);
        if (i < p->count && ms > p->cost_ms[i]) {
            p->cost_known += !p->cost_ms[i];
            p->cost_ms[i] = (uint32_t)ms;
        }
    }
    fclose(f);
}
// 记一份实测（≥ CANON_SLOW_MS 才调）：比表里大才改，改了就整表重写（写临时文件 → fsync → rename，进程被杀不留半张表）
static void canon_hex8(char out[17], const uint8_t key[8]) {
    static const char digit[] = "0123456789abcdef";
    for (int i = 0; i < 8; ++i) { out[2 * i] = digit[key[i] >> 4]; out[2 * i + 1] = digit[key[i] & 15]; }
    out[16] = 0;
}
static int canon_cost_store_locked(const struct nvk_gfx_warm_plan *p) {
    char dir[sizeof p->cost_path], tmp[sizeof p->cost_path + 8];
    snprintf(dir, sizeof dir, "%s", p->cost_path);
    char *slash = strrchr(dir, '/');
    if (!slash) return 0;
    *slash = 0;
    if (mkdir(dir, 0700) && errno != EEXIST) return 0;
    snprintf(tmp, sizeof tmp, "%s.tmp", p->cost_path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return 0;
    int ok = 1;
    for (size_t i = 0; ok && i < p->count; ++i) {
        if (!p->cost_ms[i]) continue;
        char vs[17], fs[17], row[64];
        canon_hex8(vs, p->pairs[i].key[0]);
        canon_hex8(fs, p->pairs[i].key[1]);
        const int n = snprintf(row, sizeof row, "%s\t%s\t%u\n", vs, fs, (unsigned)p->cost_ms[i]);
        ok = n > 0 && write(fd, row, (size_t)n) == n;
    }
    ok = ok && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (!ok || rename(tmp, p->cost_path)) { unlink(tmp); return 0; }
    return 1;
}
static void canon_cost_note(struct nvk_gfx_warm_plan *p, size_t index, uint64_t wall_ms) {
    if (!p->cost_ms || !p->cost_path[0] || index >= p->count) return;
    const uint32_t ms = wall_ms > UINT32_MAX ? UINT32_MAX : (uint32_t)wall_ms;
    pthread_mutex_lock(&canon_cost_mu);
    int stored = -1;
    if (ms > p->cost_ms[index]) {
        p->cost_known += !p->cost_ms[index];
        p->cost_ms[index] = ms;
        stored = canon_cost_store_locked(p);
    }
    pthread_mutex_unlock(&canon_cost_mu);
    if (!stored) nvn_plat_log(NVN_PLAT_LOG_WARN, "warm", "规范配方实测耗时表写不进（下一局这份没有实测、按程序大小判）");
}

int nvk_gfx_warm_begin(struct nvk_gfx_warm_plan **out, int (*stopping)(void *), void *user) {
    *out = NULL;
    if (!nvn_plat_flag("nvk_libpack_gfx_warm", 1) || nvn_plat_flag("no_libpack", 0) || shader_enter()) { nvk_gfx_hints_close(); return 0; }
    const char *root = getenv("S2A_SHADER_REVISION_ROOT");
    struct nvk_gfx_warm_plan *p = calloc(1, sizeof *p);
    if (!p) { nvk_gfx_hints_close(); shader_leave(); return 0; }
    p->start = now_ns();
    p->stopping = stopping;
    p->user = user;
    int pairs_fd = -1, manifest_fd = -1;
    char *late_data = NULL;
    size_t late_bytes = 0;
    if (!root || canon_stopping(p)) goto skip;
    const int late_fd = canon_pairs_open(root, "pso_late.tsv", 1);
    if (late_fd >= 0) {
        late_data = canon_late_read(late_fd, &late_bytes);
        close(late_fd);
        if (!late_data) canon_late_invalid(p);
    } else if (errno != ENOENT) canon_late_invalid(p);
    // A combined receipt must not hide a lost primary object. Preserve legacy reads without a companion.
    pairs_fd = canon_pairs_open(root, "shader_pairs.tsv", late_data != NULL);
    const int pairs_missing = pairs_fd < 0 && errno == ENOENT;
    manifest_fd = canon_pairs_open(root, "pso_manifest.tsv", late_data != NULL);
    const int manifest_missing = manifest_fd < 0 && errno == ENOENT;
    p->source_errors = (pairs_fd < 0 && !pairs_missing) + (manifest_fd < 0 && !manifest_missing);
    if (pairs_fd < 0 && manifest_fd < 0 && !late_data) {
        nvn_plat_log(NVN_PLAT_LOG_INFO, "warm", p->source_errors
            ? "libpack_gfx_canon skipped=unreadable_inputs candidates=0"
            : "libpack_gfx_canon skipped=no_shader_pairs_or_manifest candidates=0");
        goto skip;
    }
    if (!nvn_gpu_vk_gfx_warm_supported()) {
        nvn_plat_log(NVN_PLAT_LOG_INFO, "warm", "libpack_gfx_canon skipped=shared_monolithic_cache_unavailable");
        goto skip;
    }
    if (s2a_direct_provider_compile_context(&p->pc) || !p->pc.profile_hash || !p->pc.translator_closure ||
        !nvn_gpu_vk_pipe_cache_status(&p->before, 0))
        goto skip;
    // v4 receipts could mark a blob complete while skipping the now-padded pairs.
    lp_warm_marker(p->mark_dir, p->mark, root, "libpack-gfx-canon", "nvk-libpack-gfx-canon-v5", &p->before, &p->pc);
    if (late_data) canon_late_mark(p->mark, late_data, late_bytes);
    if (p->late.status == LATE_INVALID || (late_data && p->source_errors)) p->mark_dir[0] = 0;
    if (lp_warm_mark_hit(p->mark_dir, p->mark, &p->before)) {
        nvn_plat_log(NVN_PLAT_LOG_INFO, "warm", "libpack_gfx_canon complete=1 source=driver_cache built=0");
        goto skip;
    }
    char dir[1200];
    if (s2a_libpack_open_root(&p->lp, root, dir, sizeof dir, NULL, 0) != S2A_LIBPACK_ROOT_OPEN) goto skip;
    p->dcc = depth_clip_cap();
    nvn_hmap pairs;
    nvn_hm_init(&pairs, sizeof p->pairs[0].key);
    if (pairs_fd >= 0) p->source_errors += !canon_pairs_read(p, pairs_fd, 0, &pairs);
    pairs_fd = -1;
    if (manifest_fd >= 0) p->source_errors += !canon_pairs_read(p, manifest_fd, 1, &pairs);
    manifest_fd = -1;
    if (late_data) {
        if (canon_late_parse(p, &pairs, late_data, late_bytes)) p->late.status = LATE_VALID;
        else if (!canon_stopping(p)) canon_late_invalid(p);
    }
    free(late_data);
    late_data = NULL;
    free(pairs.slots);
    struct nvk_driver_cache_status measured;
    if (canon_stopping(p) || !p->count || !nvn_gpu_vk_pipe_cache_status(&measured, 1) ||
        measured.epoch != p->before.epoch) goto skip;
    p->before.live_bytes = measured.live_bytes;
    for (size_t i = 0; i < p->count; ++i) p->pairs_only += !p->pairs[i].first;
    qsort(p->pairs, p->count, sizeof *p->pairs, canon_pair_compare);
    canon_cost_load(p);
    p->keys_owner = canon_install_keys(p);
    if (p->keys_owner) canon_order_build(p);
    else if (!atomic_load(&g_canon_nkeys)) nvk_gfx_hints_close();
    *out = p;
    shader_leave();
    return (int)p->count;
skip:
    if (!atomic_load(&g_canon_nkeys)) nvk_gfx_hints_close();
    free(late_data);
    if (pairs_fd >= 0) close(pairs_fd);
    if (manifest_fd >= 0) close(manifest_fd);
    nvk_gfx_warm_end(p);
    shader_leave();
    return 0;
}

// 大配方同时只建一份（12-18 真机读数：规范表里程序 4.5–6.3 MB 的几份，单份驱动建管线 55–287 秒、几乎全是 CPU；
//   4 路同时落在这几份上时 4–5 分钟没有一路空出来，这段里玩家走到的新场景只能当场建。程序 ≥2 MiB 的这批同一时刻只许一路建，
//   别的路取到就让开改取别的；槽空时先建让开过的；只剩它们时等槽）。门槛取实测最小那份（4.47 MiB）一半以下，留余量；收尾一行报各档份数与耗时
//   判据先看实测耗时表（canon_cost_load）：这份上次冷建 ≥ CANON_HEAVY_MS 就算大、不到就不算（程序再大也不限）；没测过才按程序大小。
//   CANON_HEAVY_MS：同一真机局里大配方单份 55–287 秒、其余最慢一份 2.1 秒，10 秒落在中间，一份占一路 10 秒以上才值得限
#define CANON_HEAVY_BYTES (2u << 20)
#define CANON_HEAVY_MS 10000u
static _Thread_local int t_canon_heavy;   // 本线程这一份占着大配方槽
static int canon_is_heavy(struct nvk_gfx_warm_plan *p, size_t index, size_t bytes) {
    const uint32_t ms = p->cost_ms && index < p->count ? p->cost_ms[index] : 0;
    if (ms) {
        if (ms >= CANON_HEAVY_MS) { atomic_fetch_add_explicit(&p->heavy_by_cost, 1, memory_order_relaxed); return 1; }
        if (bytes >= CANON_HEAVY_BYTES) atomic_fetch_add_explicit(&p->light_by_cost, 1, memory_order_relaxed);
        return 0;
    }
    if (bytes < CANON_HEAVY_BYTES) return 0;
    atomic_fetch_add_explicit(&p->heavy_by_size, 1, memory_order_relaxed);
    return 1;
}
// 返回 2 = 不是大配方；1 = 占到槽；0 = 让开（序号进 deferred、状态记 3）；-1 = 等槽时停局
static int canon_heavy_gate(struct nvk_gfx_warm_plan *p, size_t index, size_t bytes, int may_defer) {
    if (!canon_is_heavy(p, index, bytes)) return 2;
    for (;;) {
        int idle = 0;
        if (atomic_compare_exchange_strong_explicit(&p->heavy_busy, &idle, 1, memory_order_acq_rel, memory_order_acquire)) return 1;
        if (may_defer) {
            pthread_mutex_lock(&canon_pick_mu);
            if (!p->deferred) p->deferred = malloc(p->count * sizeof *p->deferred);
            const int queued = p->deferred != NULL;
            if (queued) {
                p->deferred[p->ndeferred++] = (uint32_t)index;   // 每份同一时刻最多在队里一次，容量 = 份数
                ++p->deferrals;
                atomic_store_explicit(&g_canon_state[index], 3, memory_order_relaxed);
            }
            pthread_mutex_unlock(&canon_pick_mu);
            if (queued) return 0;
            may_defer = 0;   // 记不下就等槽
        }
        if (canon_stopping(p)) return -1;
        nanosleep(&(const struct timespec){.tv_nsec = 20000000L}, NULL);
    }
}
static void canon_heavy_release(struct nvk_gfx_warm_plan *p) {
    atomic_store_explicit(&p->heavy_busy, 0, memory_order_release);
}

static enum canon_result canon_compile(struct nvk_gfx_warm_plan *p, const struct canon_pair *pair, int may_defer) {
    if (canon_stopping(p)) return CANON_STOPPED;
    uint8_t key[6][8] = {{0}};
    memcpy(key, pair->key, sizeof pair->key);
    const int dcc = p->dcc;
    struct s2a_libpack_gfx gfx = {
        .topology = "Triangles", .profile_json = p->pc.profile_json, .profile_bytes = p->pc.profile_bytes,
        .storage_alignment = p->pc.storage_buffer_offset_alignment, .speculative = 1, .zremap = !dcc,
        .static_c0_reads = atomic_load_explicit(&g_libpack_c0_reads, memory_order_relaxed) != 0,
    };
    uint8_t *bytes = NULL;
    size_t size = 0;
    char why[192] = "";
    int got;
    { const uint64_t tf0 = now_ns(); got = s2a_libpack_program_v1(p->lp, key, 3, &gfx, p->pc.direct_abi, p->pc.profile_hash,
                                     p->pc.translator_closure, &bytes, &size, why, sizeof why); t_canon_fetch_ns += now_ns() - tf0; }
    if (got == S2A_LIBPACK_REJECT && gfx.zremap && strstr(why, "vsdepth_") &&
        !(p->late.status == LATE_VALID && strstr(why, "vsdepth_nomem")) && !canon_stopping(p)) {
        // Some modules cannot be remapped. Their original variant can still warm zero-to-one draws.
        gfx.zremap = 0;
        why[0] = 0;
        { const uint64_t tf0 = now_ns(); got = s2a_libpack_program_v1(p->lp, key, 3, &gfx, p->pc.direct_abi, p->pc.profile_hash,
                                    p->pc.translator_closure, &bytes, &size, why, sizeof why); t_canon_fetch_ns += now_ns() - tf0; }
    }
    if (got != S2A_LIBPACK_HIT) {
        free(bytes);
        const enum canon_result result = got == S2A_LIBPACK_MISS ? CANON_MISSING :
                                         p->late.status == LATE_VALID ? CANON_FAILED : CANON_REFLECTION;
        return result;
    }
    if (canon_stopping(p)) { free(bytes); return CANON_STOPPED; }
    t_canon_bytes = size;
    const int gate = canon_heavy_gate(p, (size_t)(pair - p->pairs), size, may_defer);
    if (gate == 0) { free(bytes); return CANON_DEFERRED; }
    if (gate < 0) { free(bytes); return CANON_STOPPED; }
    t_canon_heavy = gate == 1;
    nvn_gpu_pipe_desc desc;
    struct lp_build_options opt = {
        .canon = &desc, .c0_bound = nvn_plat_flag("nvk_c0_bound", 1) != 0,
        .fu_reflection = atomic_load_explicit(&g_fu_reflection, memory_order_relaxed),
    };
    const uint8_t unpublished[32] = {0};
    const struct s2a_source_entry_view views[RP_PROG_STAGES] = {{.key = key[0]}, {.key = key[1]}};
    const uint64_t tb0 = now_ns();
    struct entry *e = build_graphics(bytes, size, views, 3, unpublished, 1, &opt);
    t_canon_build_ns += now_ns() - tb0;
    free(bytes);
    enum canon_result result;
    if (canon_stopping(p)) result = CANON_STOPPED;
    else if (p->late.status == LATE_VALID && opt.canon_oom) result = CANON_FAILED;
    else if (opt.canon_unproven) result = CANON_INTERFACE;
    else if (!e || e->failed || e->outputs_unknown) result = p->late.status == LATE_VALID ? CANON_FAILED : CANON_REFLECTION;
    else if (e->prog.layer_out || e->prog.adv_blend)
        result = CANON_REFLECTION;
    else {
        desc.st[0].sh = e->prog.sh[0];
        desc.st[1].sh = e->prog.sh[1];
        desc.clip_neg1 = (uint8_t)dcc;
        nvn_gpu_pipe_warm_scope(1);
        result = CANON_UNSUPPORTED;
        for (uint32_t index = pair->first; index; index = p->recipes[index - 1].next) {
            if (canon_stopping(p)) { result = CANON_STOPPED; break; }
            const struct canon_recipe_hint *hint = &p->recipes[index - 1].hint;
            nvn_gpu_pipe_desc exact = desc;
            if (!canon_apply_hint(&exact, hint, e->prog.color_out_mask)) {
                atomic_fetch_add(&p->recipe_unsupported, 1);
                continue;
            }
            const nvn_gpu_rc r = canon_vk_pipeline(&exact, 0);
            if (nvn_gpu_ok(r)) {
                atomic_fetch_add(&p->recipe_built, 1);
                result = CANON_COMPILED;
            } else if (r.code == NVN_GPU_E_STOPPED) {
                result = CANON_STOPPED;
                break;
            } else if (r.code == NVN_GPU_E_UNSUPPORTED || r.code == NVN_GPU_E_LAYOUT) {
                atomic_fetch_add(&p->recipe_unsupported, 1);
            } else {
                atomic_fetch_add(&p->recipe_failed, 1);
            }
        }
        if (result == CANON_UNSUPPORTED && !canon_stopping(p)) {
            const nvn_gpu_rc r = canon_vk_pipeline(&desc, 0);
            if (nvn_gpu_ok(r) && desc.cfmt[0] == NVN_FORMAT_RGBA8 && desc.chmask.mask == 0xf && !canon_stopping(p)) {
                desc.cfmt[0] = NVN_FORMAT_RGBA16F;
                desc.color.blend_en = 1;
                desc.blend[0] = (blend_st){.src_rgb = NVN_BLEND_FUNC_SRC_ALPHA, .dst_rgb = NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA,
                    .src_a = NVN_BLEND_FUNC_ONE, .dst_a = NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA,
                    .eq_rgb = NVN_BLEND_EQUATION_ADD, .eq_a = NVN_BLEND_EQUATION_ADD};
                const nvn_gpu_rc guard = canon_vk_pipeline(&desc, 1);
                if (nvn_gpu_ok(guard)) atomic_fetch_add(&p->nan_guard, 1);
                else if (guard.code != NVN_GPU_E_UNSUPPORTED && guard.code != NVN_GPU_E_STOPPED)
                    atomic_fetch_add(&p->nan_failed, 1);
            }
            result = nvn_gpu_ok(r) ? CANON_COMPILED : r.code == NVN_GPU_E_UNSUPPORTED || r.code == NVN_GPU_E_LAYOUT
                ? CANON_UNSUPPORTED : r.code == NVN_GPU_E_STOPPED ? CANON_STOPPED : CANON_FAILED;
        }
        if (canon_stopping(p)) result = CANON_STOPPED;
        if (result == CANON_COMPILED && pair->late_first)
            canon_late_build(p, pair, &desc, e->prog.color_out_mask);
        if (result == CANON_COMPILED && gfx.zremap) atomic_fetch_add(&p->zremap, 1);
        nvn_gpu_pipe_warm_scope(0);
    }
    entry_free(e);
    return result;
}

void nvk_gfx_warm_build(struct nvk_gfx_warm_plan *p, size_t index) {
    if (!p || index >= p->count) return;
    if (shader_enter()) { atomic_fetch_add(&p->results[CANON_STOPPED], 1); return; }
    int hinted, may_defer, along;
    enum canon_result result;
    uint64_t wall_ms, cpu_ms;
    const size_t asked = index;
    for (;;) {   // 每次调用恰好建一份：取到的大配方让开了就改取别的（canon_heavy_gate）
        pthread_mutex_lock(&canon_pick_mu);
        index = canon_pick(p, asked, &hinted, &may_defer);
        pthread_mutex_unlock(&canon_pick_mu);
        // 单份耗时读数：≥2 秒的记一行（取程序 / 搭描述 / 建管线分段）；各档程序大小的份数与耗时收尾报
        t_canon_fetch_ns = t_canon_build_ns = t_canon_vk_ns = t_canon_bytes = 0;
        along = atomic_fetch_add_explicit(&g_canon_inflight, 1, memory_order_relaxed);
        const uint64_t w0 = now_ns(), c0 = canon_thread_cpu_ns();
        result = canon_compile(p, &p->pairs[index], may_defer);
        wall_ms = (now_ns() - w0) / 1000000u;
        cpu_ms = (canon_thread_cpu_ns() - c0) / 1000000u;
        atomic_fetch_sub_explicit(&g_canon_inflight, 1, memory_order_relaxed);
        if (t_canon_heavy) { canon_heavy_release(p); t_canon_heavy = 0; }
        if (result != CANON_DEFERRED) break;
    }
    {
        const uint64_t b = t_canon_bytes;
        const unsigned at = b < (1u << 20) ? 0 : b < (2u << 20) ? 1 : b < (4u << 20) ? 2 : 3;
        atomic_fetch_add_explicit(&p->size_n[at], 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&p->size_ms[at], wall_ms, memory_order_relaxed);
    }
    if (wall_ms >= CANON_SLOW_MS && result != CANON_STOPPED) canon_cost_note(p, index, wall_ms);
    if (wall_ms >= CANON_SLOW_MS) {
        size_t late = 0;
        for (uint32_t i = p->pairs[index].late_first; i; i = p->late.recipes[i-1].next) ++late;
        char b[384];
        snprintf(b, sizeof b, "规范配方建得慢：第 %zu 份 墙钟 %llu 毫秒（取程序 %llu、搭描述 %llu、建管线 %llu）、本线程 CPU %llu 毫秒；程序 %llu 字节；晚深度变体 %zu 个；起建时另有 %d 份规范在建；结果 %d；%s",
                 index, (unsigned long long)wall_ms, (unsigned long long)(t_canon_fetch_ns / 1000000u),
                 (unsigned long long)(t_canon_build_ns / 1000000u), (unsigned long long)(t_canon_vk_ns / 1000000u),
                 (unsigned long long)cpu_ms, (unsigned long long)t_canon_bytes, late, along, (int)result,
                 hinted == 1 ? "按程序创建取的" : hinted == 2 ? "按种子表首用序取的" : hinted == 3 ? "按种子表首用序取的（程序已建）" : "按键序取的");
        nvn_plat_log(NVN_PLAT_LOG_INFO, "warm", b);
    }
    if (p->keys_owner) atomic_store_explicit(&g_canon_state[index], 2, memory_order_relaxed);
    const size_t built = atomic_fetch_add_explicit(&g_canon_next, 1, memory_order_relaxed) + 1;
    if (hinted) {
        pthread_mutex_lock(&canon_pick_mu);
        const size_t h = hinted == 1 ? ++p->hinted : ++p->ordered;
        const size_t nh = p->hinted, no = p->ordered;
        pthread_mutex_unlock(&canon_pick_mu);
        if (!(h & (h - 1)) || !(h % 64))
        {
            char b[160];
            snprintf(b, sizeof b, "规范预热提前建：按程序创建 %zu 份、按种子表首用序 %zu 份（共建 %zu 份，其余按键序）", nh, no, built);
            nvn_plat_log(NVN_PLAT_LOG_INFO, "warm", b);
        }
    }
    // A deterministic miss cannot produce a variant. A transient failure must retry.
    if (result != CANON_COMPILED && result != CANON_STOPPED && p->pairs[index].late_first) {
        size_t skipped = 0;
        for (uint32_t i = p->pairs[index].late_first; i; i = p->late.recipes[i-1].next) ++skipped;
        if (result == CANON_FAILED) p->late.failed += skipped;
        else p->late.pair_unavailable += skipped;
    }
    atomic_fetch_add(&p->results[result], 1);
    shader_leave();
}

void nvk_gfx_warm_finished(struct nvk_gfx_warm_plan *p) {
    if (!p) return;
    {
        size_t n[4];
        uint64_t ms[4];
        for (int i = 0; i < 4; ++i) { n[i] = atomic_load(&p->size_n[i]); ms[i] = atomic_load(&p->size_ms[i]); }
        char b[512];
        snprintf(b, sizeof b, "规范配方按程序大小：<1 MiB %zu 份 %.1f 秒、1–2 MiB %zu 份 %.1f 秒、2–4 MiB %zu 份 %.1f 秒、≥4 MiB %zu 份 %.1f 秒；"
                 "大配方同时只建一份：按实测耗时（≥%u 秒）判大 %zu 次、没测过按程序 ≥2 MiB 判大 %zu 次、程序大但实测快不限 %zu 次，"
                 "取到时槽被占让开 %zu 次；实测耗时表读到 %zu 行、本局表里有实测 %zu 份",
                 n[0], ms[0] / 1e3, n[1], ms[1] / 1e3, n[2], ms[2] / 1e3, n[3], ms[3] / 1e3, CANON_HEAVY_MS / 1000u,
                 atomic_load(&p->heavy_by_cost), atomic_load(&p->heavy_by_size), atomic_load(&p->light_by_cost),
                 p->deferrals, p->cost_rows, p->cost_known);
        nvn_plat_log(NVN_PLAT_LOG_INFO, "warm", b);
    }
    struct nvk_driver_cache_status after = {0};
    const int measured = nvn_gpu_vk_pipe_cache_status(&after, 1);
    size_t attempted = 0;
    for (unsigned i = 0; i < CANON_RESULTS; ++i) attempted += atomic_load(&p->results[i]);
    p->generation = after.created;
    p->finished = 1;
    p->complete = measured && after.epoch == p->before.epoch && p->generation && attempted == p->count &&
        atomic_load(&p->results[CANON_COMPILED]) && !atomic_load(&p->results[CANON_FAILED]) &&
        !atomic_load(&p->nan_failed) && !atomic_load(&p->recipe_failed) &&
        !atomic_load(&p->results[CANON_STOPPED]) && after.live_bytes <= NVK_DRIVER_CACHE_LIMIT();
    if (p->late.status == LATE_INVALID) p->complete = 0;
    if (p->late.status == LATE_VALID) {
        struct canon_late *l = &p->late;
        const size_t remaining = canon_late_remaining(l);
        if (canon_stopping(p) || p->results[CANON_STOPPED]) l->stopped += remaining;
        else l->failed += remaining;
        p->complete = p->complete && !p->source_errors && !p->bad_rows && !canon_stopping(p) &&
                      l->compiled + l->unsupported + l->pair_unavailable == l->count &&
                      !l->failed && !l->stopped && !l->budget_time && !l->cache_full &&
                      !l->timed_out && !after.partial;
    }
    free(p->late.recipes);
    p->late.recipes = NULL;
    canon_stats(p, after.live_bytes, measured);
    s2a_libpack_close(p->lp);
    p->lp = NULL;
    free(p->recipes);
    p->recipes = NULL;
    free(p->pairs);
    p->pairs = NULL;
}

void nvk_gfx_warm_persist(struct nvk_gfx_warm_plan *p) {
    if (!p || !p->complete || !p->mark_dir[0] || canon_stopping(p)) return;
    if (!p->requested) {
        p->requested = 1;
        nvn_gpu_vk_pipe_cache_flush(now_ns() + 250000000ull);
    }
    if (canon_stopping(p)) return;
    const int stored = lp_warm_mark_store(p->mark_dir, p->mark, p->before.epoch, p->generation);
    if (!stored) return;
    p->mark_dir[0] = 0;
    nvn_plat_log(stored > 0 ? NVN_PLAT_LOG_INFO : NVN_PLAT_LOG_WARN, "warm",
                 stored > 0 ? "libpack_gfx_canon complete=1 source=committed_driver_cache"
                        : "libpack_gfx_canon complete=0 reason=marker_write_failed");
}
