// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// RenderPass 跨局轻清单异步预暖（rp_pre.tsv，Step 2D4-B）：
//   1. 动机：Mali 9400 进景长帧实测后端 vkCreateRenderPass 占 12.01 + 8.29 = 20.30 ms；
//      VkRenderPass 不占显存（仅几十 KiB 驱动元数据），且完全由 (natt, ncol, has_depth, att[], col[], dref)
//      与 pass_deps(g.rp_dep_narrow) 唯一确定，无客体地址或像素依赖。
//   2. 做法：记录本局缓存入 g_pc_rp 的唯一 RenderPass 描述符（上限 256 条），2s 防抖 + close 时原子落盘
//      <cache_dir>/rp_pre.tsv（按 vendor:device:driver:rp_dep_narrow 隔离）；下局 nvn_gpu_open 后台线程
//      在 g_pc_mu 锁外调 vkCreateRenderPass 并装入 g_pc_rp，前台 pc_pass() O(1) 散列快检零创建命中；
//      会话收尾 nvn_gpu_close 先 rpp_stop_until() 回收线程，再由既有 pc_destroy_all() 统一销毁全部句柄。
//   3. 开关：nvk_rp_pre=1（缺省开；0 = 零线程零盘），nvk_pass_cache=0 时自动关闭。

#define RPP_MAX_ROWS          256u
#define RPP_SAVE_DEBOUNCE_NS  UINT64_C(2000000000)

enum {
    RPP_STAT_MANIFEST_ROWS,
    RPP_STAT_PRE_OK,
    RPP_STAT_PRE_HIT,
    RPP_STAT_SAVED_ROWS,
    RPP_STAT_N
};

struct rpp_key {
    uint32_t natt, ncol;
    int has_depth;
    VkAttachmentDescription att[9];
    VkAttachmentReference col[8], dref;
    uint64_t hash;
};

static pthread_mutex_t g_rpp_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_rpp_cv;
static int g_rpp_cv_ready;
static pthread_t g_rpp_thread;
static int g_rpp_on;
static int g_rpp_started, g_rpp_running, g_rpp_stopping, g_rpp_load_manifest;
static int g_rpp_dirty;
static uint64_t g_rpp_dirty_since;
static char g_rpp_dir[512], g_rpp_path[544], g_rpp_scope[128];

static struct rpp_key g_rpp_rows[RPP_MAX_ROWS];
static uint32_t g_rpp_nrow;
static uint64_t g_rpp_stat[RPP_STAT_N];

static uint64_t pc_rp_hash_bytes(const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    uint64_t h = 0x9e3779b97f4a7c15ull;
    for (; n >= 8; b += 8, n -= 8) {
        uint64_t w;
        memcpy(&w, b, 8);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    if (n) {
        uint64_t w = 0;
        memcpy(&w, b, n);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h;
}

static uint64_t pc_rp_key_hash(const struct pc_rp *k) {
    return pc_rp_hash_bytes(k, offsetof(struct pc_rp, rp));
}

static void rpp_key_from_pc(struct rpp_key *dst, const struct pc_rp *src) {
    memset(dst, 0, sizeof *dst);
    dst->natt = src->natt;
    dst->ncol = src->ncol;
    dst->has_depth = src->has_depth;
    if (src->natt) memcpy(dst->att, src->att, src->natt * sizeof src->att[0]);
    if (src->ncol) memcpy(dst->col, src->col, src->ncol * sizeof src->col[0]);
    if (src->has_depth) dst->dref = src->dref;
    dst->hash = src->hash;
}

static void pc_from_rpp_key(struct pc_rp *dst, const struct rpp_key *src) {
    memset(dst, 0, sizeof *dst);
    dst->natt = src->natt;
    dst->ncol = src->ncol;
    dst->has_depth = src->has_depth;
    if (src->natt) memcpy(dst->att, src->att, src->natt * sizeof src->att[0]);
    if (src->ncol) memcpy(dst->col, src->col, src->ncol * sizeof src->col[0]);
    if (src->has_depth) dst->dref = src->dref;
    dst->hash = pc_rp_key_hash(dst);
}

static int rpp_key_eq(const struct rpp_key *a, const struct rpp_key *b) {
    return a->hash == b->hash &&
           a->natt == b->natt && a->ncol == b->ncol && a->has_depth == b->has_depth &&
           (!a->natt || memcmp(a->att, b->att, a->natt * sizeof a->att[0]) == 0) &&
           (!a->ncol || memcmp(a->col, b->col, a->ncol * sizeof a->col[0]) == 0) &&
           (!a->has_depth || memcmp(&a->dref, &b->dref, sizeof a->dref) == 0);
}

static int rpp_parse_u32(const char **pp, uint32_t *out) {
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') p++;
    if (*p < '0' || *p > '9') return 0;
    char *end = NULL;
    unsigned long v = strtoul(p, &end, 10);
    if (!end || end == p) return 0;
    *out = (uint32_t)v;
    *pp = end;
    return 1;
}

static uint32_t rpp_read_manifest(struct rpp_key out[RPP_MAX_ROWS]) {
    if (!g_rpp_path[0]) return 0;
    FILE *f = fopen(g_rpp_path, "r");
    if (!f) return 0;
    char line[1536], header[192];
    snprintf(header, sizeof header, "S2A_RP_PRE_V1\t%s\n", g_rpp_scope);
    if (!fgets(line, sizeof line, f) || strcmp(line, header) != 0) {
        fclose(f);
        return 0;
    }
    uint32_t n = 0;
    while (n < RPP_MAX_ROWS && fgets(line, sizeof line, f)) {
        const char *p = line;
        uint32_t natt = 0, ncol = 0, hd = 0;
        if (!rpp_parse_u32(&p, &natt) || !rpp_parse_u32(&p, &ncol) || !rpp_parse_u32(&p, &hd) ||
            natt == 0 || natt > 9 || ncol > 8 || hd > 1) {
            n = 0;
            break;
        }
        struct pc_rp tmp;
        memset(&tmp, 0, sizeof tmp);
        tmp.natt = natt;
        tmp.ncol = ncol;
        tmp.has_depth = (int)hd;
        int ok = 1;
        for (uint32_t i = 0; ok && i < natt; i++) {
            uint32_t v[9];
            for (int k = 0; k < 9; k++) if (!rpp_parse_u32(&p, &v[k])) { ok = 0; break; }
            if (!ok) break;
            tmp.att[i].flags = (VkAttachmentDescriptionFlags)v[0];
            tmp.att[i].format = (VkFormat)v[1];
            tmp.att[i].samples = (VkSampleCountFlagBits)v[2];
            tmp.att[i].loadOp = (VkAttachmentLoadOp)v[3];
            tmp.att[i].storeOp = (VkAttachmentStoreOp)v[4];
            tmp.att[i].stencilLoadOp = (VkAttachmentLoadOp)v[5];
            tmp.att[i].stencilStoreOp = (VkAttachmentStoreOp)v[6];
            tmp.att[i].initialLayout = (VkImageLayout)v[7];
            tmp.att[i].finalLayout = (VkImageLayout)v[8];
        }
        for (uint32_t i = 0; ok && i < ncol; i++) {
            uint32_t a = 0, l = 0;
            if (!rpp_parse_u32(&p, &a) || !rpp_parse_u32(&p, &l)) { ok = 0; break; }
            tmp.col[i].attachment = a;
            tmp.col[i].layout = (VkImageLayout)l;
        }
        if (ok && hd) {
            uint32_t a = 0, l = 0;
            if (!rpp_parse_u32(&p, &a) || !rpp_parse_u32(&p, &l)) ok = 0;
            else { tmp.dref.attachment = a; tmp.dref.layout = (VkImageLayout)l; }
        }
        while (*p == ' ' || *p == '\t') p++;
        if (!ok || (*p != '\n' && *p != '\0')) {
            n = 0;
            break;
        }
        tmp.hash = pc_rp_key_hash(&tmp);
        rpp_key_from_pc(&out[n++], &tmp);
    }
    if (ferror(f)) n = 0;
    fclose(f);
    return n;
}

static int rpp_cache_mkdir(void) {
    if (!g_rpp_dir[0]) return 0;
    if (mkdir(g_rpp_dir, 0700) == 0 || errno == EEXIST) return 1;
    if (errno != ENOENT) return 0;
    char parent[sizeof g_rpp_dir];
    memcpy(parent, g_rpp_dir, sizeof parent);
    char *slash = strrchr(parent, '/');
    if (!slash || slash == parent) return 0;
    *slash = 0;
    if (mkdir(parent, 0700) != 0 && errno != EEXIST) return 0;
    return mkdir(g_rpp_dir, 0700) == 0 || errno == EEXIST;
}

static void rpp_write_manifest(const struct rpp_key rows[RPP_MAX_ROWS], uint32_t nrow) {
    if (!g_rpp_path[0] || !nrow || !rpp_cache_mkdir()) return;
    char tmp[sizeof g_rpp_path + 16];
    snprintf(tmp, sizeof tmp, "%s.tmp.XXXXXX", g_rpp_path);
    int fd = mkstemp(tmp);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return; }
    int ok = fprintf(f, "S2A_RP_PRE_V1\t%s\n", g_rpp_scope) > 0;
    for (uint32_t i = 0; ok && i < nrow; i++) {
        const struct rpp_key *r = &rows[i];
        ok = fprintf(f, "%u %u %u", r->natt, r->ncol, r->has_depth ? 1u : 0u) > 0;
        for (uint32_t j = 0; ok && j < r->natt; j++) {
            const VkAttachmentDescription *a = &r->att[j];
            ok = fprintf(f, " %u %u %u %u %u %u %u %u %u",
                         (unsigned)a->flags, (unsigned)a->format, (unsigned)a->samples,
                         (unsigned)a->loadOp, (unsigned)a->storeOp,
                         (unsigned)a->stencilLoadOp, (unsigned)a->stencilStoreOp,
                         (unsigned)a->initialLayout, (unsigned)a->finalLayout) > 0;
        }
        for (uint32_t j = 0; ok && j < r->ncol; j++) {
            ok = fprintf(f, " %u %u", (unsigned)r->col[j].attachment, (unsigned)r->col[j].layout) > 0;
        }
        if (ok && r->has_depth) {
            ok = fprintf(f, " %u %u", (unsigned)r->dref.attachment, (unsigned)r->dref.layout) > 0;
        }
        if (ok) ok = fputc('\n', f) != EOF;
    }
    ok = ok && fflush(f) == 0 && fsync(fd) == 0;
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, g_rpp_path) != 0) {
        unlink(tmp);
        return;
    }
    __atomic_store_n(&g_rpp_stat[RPP_STAT_SAVED_ROWS], nrow, __ATOMIC_RELAXED);
    int dir = open(g_rpp_dir, O_RDONLY);
    if (dir >= 0) { (void)fsync(dir); close(dir); }
}

static void rpp_prewarm_one(const struct rpp_key *rk) {
    struct pc_rp k;
    pc_from_rpp_key(&k, rk);

    // 先查 g_pc_rp，前台已建则跳过
    pthread_mutex_lock(&g_pc_mu);
    for (uint32_t i = 0; i < g_pc_nrp; i++) {
        if (g_pc_rp[i].hash == k.hash && memcmp(&g_pc_rp[i], &k, offsetof(struct pc_rp, rp)) == 0) {
            pthread_mutex_unlock(&g_pc_mu);
            return;
        }
    }
    pthread_mutex_unlock(&g_pc_mu);

    VkSubpassDescription sp;
    memset(&sp, 0, sizeof sp);
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = k.ncol;
    sp.pColorAttachments = k.ncol ? k.col : NULL;
    sp.pDepthStencilAttachment = k.has_depth ? &k.dref : NULL;
    VkSubpassDependency dep[2];
    pass_deps(dep);
    VkRenderPassCreateInfo ci;
    memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    ci.attachmentCount = k.natt;
    ci.pAttachments = k.att;
    ci.subpassCount = 1;
    ci.pSubpasses = &sp;
    ci.dependencyCount = 2;
    ci.pDependencies = dep;

    VkRenderPass pass = VK_NULL_HANDLE;
    if (vkCreateRenderPass(g.d, &ci, NULL, &pass) != VK_SUCCESS) return;

    int inserted = 0;
    pthread_mutex_lock(&g_pc_mu);
    int dup = 0;
    for (uint32_t i = 0; i < g_pc_nrp; i++) {
        if (g_pc_rp[i].hash == k.hash && memcmp(&g_pc_rp[i], &k, offsetof(struct pc_rp, rp)) == 0) {
            dup = 1;
            break;
        }
    }
    if (!dup) {
        if (g_pc_nrp == g_pc_rpcap) {
            uint32_t cap = g_pc_rpcap ? g_pc_rpcap * 2 : 64;
            struct pc_rp *n = realloc(g_pc_rp, cap * sizeof *n);
            if (n) { g_pc_rp = n; g_pc_rpcap = cap; }
        }
        if (g_pc_nrp < g_pc_rpcap) {
            k.rp = pass;
            k.prewarmed = 1;
            g_pc_rp[g_pc_nrp++] = k;
            inserted = 1;
        }
    }
    pthread_mutex_unlock(&g_pc_mu);

    if (inserted) {
        __atomic_fetch_add(&g_rpp_stat[RPP_STAT_PRE_OK], 1, __ATOMIC_RELAXED);
    } else {
        vkDestroyRenderPass(g.d, pass, NULL);
    }
}

static void *rpp_worker(void *unused) {
    (void)unused;
    pthread_mutex_lock(&g_rpp_mu);
    const int load_manifest = g_rpp_load_manifest;
    g_rpp_load_manifest = 0;
    pthread_mutex_unlock(&g_rpp_mu);
    struct rpp_key *disk = load_manifest ? calloc(RPP_MAX_ROWS, sizeof *disk) : NULL;
    uint32_t n_disk = 0;
    if (disk) {
        n_disk = rpp_read_manifest(disk);
        __atomic_store_n(&g_rpp_stat[RPP_STAT_MANIFEST_ROWS], n_disk, __ATOMIC_RELAXED);
        pthread_mutex_lock(&g_rpp_mu);
        for (uint32_t i = 0; i < n_disk && g_rpp_nrow < RPP_MAX_ROWS; i++) {
            int found = 0;
            for (uint32_t j = 0; j < g_rpp_nrow; j++) {
                if (rpp_key_eq(&g_rpp_rows[j], &disk[i])) { found = 1; break; }
            }
            if (!found) g_rpp_rows[g_rpp_nrow++] = disk[i];
        }
        pthread_mutex_unlock(&g_rpp_mu);

        for (uint32_t i = 0; i < n_disk; i++) {
            pthread_mutex_lock(&g_rpp_mu);
            const int stop = g_rpp_stopping;
            pthread_mutex_unlock(&g_rpp_mu);
            if (stop) break;
            rpp_prewarm_one(&disk[i]);
        }
        free(disk);
    }

    pthread_mutex_lock(&g_rpp_mu);
    for (;;) {
        if (g_rpp_dirty) {
            const uint64_t now = now_ns();
            const uint64_t flush_at = add_sat(g_rpp_dirty_since, RPP_SAVE_DEBOUNCE_NS);
            if (g_rpp_stopping || now >= flush_at) {
                const uint32_t snap_n = g_rpp_nrow;
                struct rpp_key *snap = snap_n ? malloc(snap_n * sizeof *snap) : NULL;
                if (snap) memcpy(snap, g_rpp_rows, snap_n * sizeof *snap);
                g_rpp_dirty = 0;
                pthread_mutex_unlock(&g_rpp_mu);
                if (snap) {
                    rpp_write_manifest(snap, snap_n);
                    free(snap);
                }
                pthread_mutex_lock(&g_rpp_mu);
                continue;
            }
            struct timespec ts;
            deadline_after(&ts, flush_at - now);
            pthread_cond_timedwait(&g_rpp_cv, &g_rpp_mu, &ts);
            continue;
        }
        if (g_rpp_stopping) break;
        pthread_cond_wait(&g_rpp_cv, &g_rpp_mu);
    }
    g_rpp_running = 0;
    pthread_cond_broadcast(&g_rpp_cv);
    pthread_mutex_unlock(&g_rpp_mu);
    return NULL;
}

static void rpp_ensure_worker_locked(void) {
    if (g_rpp_started || g_rpp_stopping || !g_rpp_path[0]) return;
    g_rpp_running = 1;
    if (pthread_create(&g_rpp_thread, NULL, rpp_worker, NULL) == 0) {
        g_rpp_started = 1;
    } else {
        g_rpp_running = 0;
    }
}

static void rpp_note_new(const struct pc_rp *k) {
    if (!g_rpp_on || !g_rpp_path[0]) return;
    struct rpp_key rk;
    rpp_key_from_pc(&rk, k);
    pthread_mutex_lock(&g_rpp_mu);
    if (!g_rpp_stopping && g_rpp_nrow < RPP_MAX_ROWS) {
        int found = 0;
        for (uint32_t i = 0; i < g_rpp_nrow; i++) {
            if (rpp_key_eq(&g_rpp_rows[i], &rk)) { found = 1; break; }
        }
        if (!found) {
            g_rpp_rows[g_rpp_nrow++] = rk;
            if (!g_rpp_dirty) {
                g_rpp_dirty = 1;
                g_rpp_dirty_since = now_ns();
            }
            rpp_ensure_worker_locked();
            pthread_cond_signal(&g_rpp_cv);
        }
    }
    pthread_mutex_unlock(&g_rpp_mu);
}

static void rpp_open(const char *cache_dir) {
    pthread_mutex_lock(&g_rpp_mu);
    if (!g_rpp_cv_ready) {
        pthread_condattr_t ca;
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_init(&g_rpp_cv, &ca);
        pthread_condattr_destroy(&ca);
        g_rpp_cv_ready = 1;
    }
    memset(g_rpp_rows, 0, sizeof g_rpp_rows);
    g_rpp_nrow = 0;
    memset(g_rpp_stat, 0, sizeof g_rpp_stat);
    g_rpp_started = g_rpp_running = g_rpp_stopping = g_rpp_load_manifest = g_rpp_dirty = 0;
    g_rpp_dirty_since = 0;
    g_rpp_dir[0] = g_rpp_path[0] = 0;

    g_rpp_on = (nvn_plat_flag("nvk_rp_pre", 1) != 0) && (nvn_plat_flag("nvk_pass_cache", 1) != 0);
    snprintf(g_rpp_scope, sizeof g_rpp_scope, "%04x:%04x:%08x:%u",
             (unsigned)g.dev->properties.vendorID,
             (unsigned)g.dev->properties.deviceID,
             (unsigned)g.dev->properties.driverVersion,
             (unsigned)g.rp_dep_narrow);

    if (g_rpp_on && cache_dir && cache_dir[0]) {
        snprintf(g_rpp_dir, sizeof g_rpp_dir, "%s", cache_dir);
        snprintf(g_rpp_path, sizeof g_rpp_path, "%s/rp_pre.tsv", cache_dir);
        if (access(g_rpp_path, R_OK) == 0) {
            g_rpp_load_manifest = 1;
            rpp_ensure_worker_locked();
        }
    }
    pthread_mutex_unlock(&g_rpp_mu);
}

static int rpp_stop_until(uint64_t deadline) {
    pthread_mutex_lock(&g_rpp_mu);
    if (!g_rpp_started) {
        g_rpp_stopping = 1;
        struct rpp_key *snap = NULL;
        uint32_t snap_n = 0;
        if (g_rpp_dirty && g_rpp_path[0] && g_rpp_nrow) {
            snap_n = g_rpp_nrow;
            snap = malloc(snap_n * sizeof *snap);
            if (snap) memcpy(snap, g_rpp_rows, snap_n * sizeof *snap);
            g_rpp_dirty = 0;
        }
        pthread_mutex_unlock(&g_rpp_mu);
        if (snap) {
            rpp_write_manifest(snap, snap_n);
            free(snap);
        }
        return 1;
    }
    g_rpp_stopping = 1;
    pthread_cond_broadcast(&g_rpp_cv);
    while (g_rpp_running) {
        const uint64_t now = now_ns();
        if (now >= deadline) {
            pthread_mutex_unlock(&g_rpp_mu);
            return 0;
        }
        struct timespec ts;
        deadline_after(&ts, deadline - now);
        pthread_cond_timedwait(&g_rpp_cv, &g_rpp_mu, &ts);
    }
    pthread_t th = g_rpp_thread;
    g_rpp_started = 0;
    uint64_t st[RPP_STAT_N];
    for (int i = 0; i < RPP_STAT_N; i++) st[i] = __atomic_load_n(&g_rpp_stat[i], __ATOMIC_RELAXED);
    const int was_on = g_rpp_on;
    pthread_mutex_unlock(&g_rpp_mu);
    pthread_join(th, NULL);
    if (was_on && (st[RPP_STAT_MANIFEST_ROWS] || st[RPP_STAT_PRE_OK] || st[RPP_STAT_SAVED_ROWS])) {
        char b[192];
        snprintf(b, sizeof b, "summary: manifest=%llu pre_ok=%llu pre_hit=%llu saved=%llu",
                 (unsigned long long)st[RPP_STAT_MANIFEST_ROWS],
                 (unsigned long long)st[RPP_STAT_PRE_OK],
                 (unsigned long long)st[RPP_STAT_PRE_HIT],
                 (unsigned long long)st[RPP_STAT_SAVED_ROWS]);
        nvn_plat_log(NVN_PLAT_LOG_INFO, "rp_pre", b);
    }
    return 1;
}

void nvn_vk_rp_pre_stats(uint64_t out[RPP_STAT_N]) {
    if (!out) return;
    for (int i = 0; i < RPP_STAT_N; i++) out[i] = __atomic_load_n(&g_rpp_stat[i], __ATOMIC_RELAXED);
}
