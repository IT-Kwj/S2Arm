// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 大池首镜像的未发布空壳。worker 存活即借用当前 VkDevice，close 在拆设备前等它退出。
// 票与清单持 bp_mu。worker 不访问回放、guest 地址、g_bmu，也不跨 Vulkan/I/O 持 bp_mu。

#define BP_MIB (1024ull * 1024)
#define BP_MIN (4 * BP_MIB)
#define BP_LIMIT (320 * BP_MIB)
#define BP_TTL_NS UINT64_C(60000000000)
#define BP_POOLS 128
#define BP_ROWS 32

enum bp_state { BP_COLD, BP_QUEUED, BP_ALLOCATING, BP_READY, BP_DISPOSING, BP_SPENT };

struct bp_pool {
    uintptr_t addr;
    uint64_t bytes, token, registered_ns, begin_ns, finish_ns, held;
    uint32_t flags;
    enum bp_state state;
    int live, valid, policy;
    nvn_gpu_buf buf;
};

struct bp_row {
    uint64_t bytes, lead_ns;
    uint32_t flags;
    int blocked;
};

struct bp_attempt {
    struct bp_pool *pool;
    uint64_t create_ns, alloc_ns, bind_ns, map_ns, required;
    int diag;
};

static pthread_mutex_t bp_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bp_cv;
static pthread_t bp_thread;
static _Atomic int bp_active;
static int bp_cv_ready, bp_started, bp_running, bp_stopping, bp_dirty, bp_diag;
static uint64_t bp_token, bp_reserved;
static struct bp_pool bp_pools[BP_POOLS];
static struct bp_row bp_rows[BP_ROWS];
static char bp_dir[512], bp_path[544], bp_scope[256];

static int buf_memory_policy(int foreground);
static nvn_gpu_rc buf_create_storage(uint64_t bytes, int mem, const void *init, int policy, int publish,
                                    struct bp_attempt *attempt, nvn_gpu_buf *out, nvn_gpu_err *err);
static int buf_publish(nvn_gpu_buf b);
static void buf_discard(nvn_gpu_buf b);
const s2a_host_api_v1 *s2a_host_get(void) __attribute__((weak));

static void bp_log(const char *fmt, ...) {
    char line[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    nvn_plat_log(NVN_PLAT_LOG_INFO, "buf_pre", line);
}

static void bp_timeline(const char *event, const struct bp_pool *p, uint64_t at) {
    if (bp_diag)
        bp_log("%s token=%llu bytes=%llu flags=0x%x registered_ns=%llu worker_begin_ns=%llu worker_end_ns=%llu at_ns=%llu",
               event, (unsigned long long)p->token, (unsigned long long)p->bytes, p->flags,
               (unsigned long long)p->registered_ns, (unsigned long long)p->begin_ns,
               (unsigned long long)p->finish_ns, (unsigned long long)at);
}

static void bp_phases(const char *lane, uint64_t token, uint64_t bytes, const struct bp_attempt *t, nvn_gpu_rc r) {
    if (t->diag)
        bp_log("%s token=%llu bytes=%llu req=%llu Create_ns=%llu Allocate_ns=%llu Bind_ns=%llu Map_ns=%llu rc=%d",
               lane, (unsigned long long)token, (unsigned long long)bytes, (unsigned long long)t->required,
               (unsigned long long)t->create_ns, (unsigned long long)t->alloc_ns,
               (unsigned long long)t->bind_ns, (unsigned long long)t->map_ns, (int)r.code);
}

static struct bp_pool *bp_find_locked(uintptr_t addr, int insert) {
    const uint64_t mix = ((uint64_t)addr >> 12) * UINT64_C(0x9e3779b97f4a7c15);
    const size_t slot = (size_t)(mix >> 57);
    struct bp_pool *reusable = NULL;
    for (size_t i = 0; i < BP_POOLS; ++i) {
        struct bp_pool *p = &bp_pools[(slot + i) % BP_POOLS];
        if (p->addr == addr) return p;
        if (!p->addr) return insert ? (reusable ? reusable : p) : NULL;
        if (!p->live && p->state == BP_SPENT && !reusable) reusable = p;
    }
    return insert ? reusable : NULL;
}

static struct bp_row *bp_row_locked(uint64_t bytes, uint32_t flags) {
    struct bp_row *empty = NULL;
    for (size_t i = 0; i < BP_ROWS; ++i) {
        struct bp_row *row = &bp_rows[i];
        if (row->bytes == bytes && row->flags == flags) return row;
        if (!row->bytes && !empty) empty = row;
    }
    return empty;
}

static void bp_cancel_locked(struct bp_pool *p) {
    p->valid = 0;
    if (p->state == BP_COLD || p->state == BP_QUEUED) p->state = BP_SPENT;
    pthread_cond_broadcast(&bp_cv);
}

static void bp_schedule_locked(struct bp_pool *p) {
    if (!p->valid || p->state != BP_COLD || p->bytes > BP_LIMIT) return;
    const struct bp_row *row = bp_row_locked(p->bytes, p->flags);
    if (row && row->bytes && !row->blocked) {
        p->state = BP_QUEUED;
        pthread_cond_signal(&bp_cv);
    }
}

int nvn_vk_buf_pre_enabled(void) {
    return atomic_load_explicit(&bp_active, memory_order_acquire);
}

void nvn_vk_buf_pre_pool_add(const void *mem, uint64_t bytes, uint32_t flags) {
    if (!nvn_vk_buf_pre_enabled() || !mem || bytes <= BP_MIN) return;
    const uintptr_t addr = (uintptr_t)mem;
    pthread_mutex_lock(&bp_mu);
    if (bp_stopping) {
        pthread_mutex_unlock(&bp_mu);
        return;
    }
    int ambiguous = 0;
    for (size_t i = 0; i < BP_POOLS; ++i) {
        struct bp_pool *p = &bp_pools[i];
        if (p->live && p->bytes == bytes && p->flags == flags) {
            bp_cancel_locked(p);
            ambiguous = 1;
        }
    }
    if (ambiguous) {
        struct bp_row *row = bp_row_locked(bytes, flags);
        if (row) {
            if (row->bytes && !row->blocked) bp_dirty = 1;
            *row = (struct bp_row){.bytes = bytes, .flags = flags, .blocked = 1};
        }
    }
    struct bp_pool *p = bp_find_locked(addr, 1);
    if (p && !p->live && (!p->addr || p->state == BP_SPENT)) {
        *p = (struct bp_pool){.addr = addr, .bytes = bytes, .token = ++bp_token,
                             .registered_ns = now_ns(), .flags = flags,
                             .state = BP_COLD, .live = 1, .valid = !ambiguous};
        bp_timeline("register", p, p->registered_ns);
        bp_schedule_locked(p);
    }
    pthread_mutex_unlock(&bp_mu);
}

void nvn_vk_buf_pre_pool_invalidate(const void *mem, uint64_t bytes) {
    if (!nvn_vk_buf_pre_enabled()) return;
    const uint64_t lo = (uintptr_t)mem, hi = add_sat(lo, bytes);
    pthread_mutex_lock(&bp_mu);
    for (size_t i = 0; i < BP_POOLS; ++i) {
        struct bp_pool *p = &bp_pools[i];
        if (p->live && p->addr < hi && lo < add_sat(p->addr, p->bytes))
            bp_cancel_locked(p);
    }
    pthread_mutex_unlock(&bp_mu);
}

void nvn_vk_buf_pre_pool_del(const void *mem) {
    if (!nvn_vk_buf_pre_enabled()) return;
    pthread_mutex_lock(&bp_mu);
    struct bp_pool *p = bp_find_locked((uintptr_t)mem, 0);
    if (p && p->live) {
        bp_cancel_locked(p);
        p->live = 0;
    }
    pthread_mutex_unlock(&bp_mu);
}

void nvn_vk_buf_pre_used(const void *mem, uint64_t token) {
    if (!token) return;
    pthread_mutex_lock(&bp_mu);
    const struct bp_pool *p = bp_find_locked((uintptr_t)mem, 0);
    if (!bp_stopping && p && p->valid && p->token == token) {
        struct bp_row *row = bp_row_locked(p->bytes, p->flags);
        if (row && !row->bytes) {
            *row = (struct bp_row){.bytes = p->bytes, .lead_ns = now_ns() - p->registered_ns, .flags = p->flags};
            bp_dirty = 1;
            pthread_cond_signal(&bp_cv);
        }
    }
    pthread_mutex_unlock(&bp_mu);
}

static int bp_reserve(struct bp_pool *p, uint64_t need) {
    const s2a_host_api_v1 *host = s2a_host_get ? s2a_host_get() : NULL;
    s2a_host_meminfo memory = {.size = sizeof memory};
    if (need > BP_LIMIT || !host || !host->meminfo || !host->meminfo->query ||
        host->meminfo->query(host->host, &memory) != 0 || !memory.total_bytes)
        return 0;
    uint64_t headroom = memory.total_bytes / 12;
    if (headroom < 512 * BP_MIB) headroom = 512 * BP_MIB;
    if (headroom > 1024 * BP_MIB) headroom = 1024 * BP_MIB;
    pthread_mutex_lock(&bp_mu);
    const int ok = !bp_stopping && p->valid && now_ns() - p->registered_ns < BP_TTL_NS &&
                   need <= BP_LIMIT - bp_reserved && memory.available_bytes >= headroom + need;
    if (ok) {
        p->held = need;
        bp_reserved += need;
    }
    pthread_mutex_unlock(&bp_mu);
    if (!ok && bp_diag)
        bp_log("reserve-denied token=%llu req=%llu available=%llu headroom=%llu",
               (unsigned long long)p->token, (unsigned long long)need,
               (unsigned long long)memory.available_bytes, (unsigned long long)headroom);
    return ok;
}

static void bp_read(struct bp_row out[BP_ROWS]) {
    FILE *f = fopen(bp_path, "r");
    if (!f) return;
    char line[sizeof bp_scope + 24], header[sizeof line];
    snprintf(header, sizeof header, "S2A_BUF_PRE_V1\t%s\n", bp_scope);
    if (!fgets(line, sizeof line, f) || strcmp(line, header)) goto invalid;
    size_t n = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long long bytes, lead;
        unsigned flags;
        int end = -1;
        if (n == BP_ROWS || sscanf(line, "%llu\t%x\t%llu%n", &bytes, &flags, &lead, &end) != 3 ||
            end < 0 || strcmp(line + end, "\n") || bytes <= BP_MIN || bytes > BP_LIMIT || lead == 0 ||
            lead > INT64_MAX)
            goto invalid;
        char canonical[96];
        snprintf(canonical, sizeof canonical, "%llu\t%08x\t%llu\n", bytes, flags, lead);
        if (strcmp(line, canonical)) goto invalid;
        for (size_t i = 0; i < n; ++i)
            if (out[i].bytes == bytes && out[i].flags == flags) goto invalid;
        out[n++] = (struct bp_row){.bytes = bytes, .lead_ns = lead, .flags = flags};
    }
    if (ferror(f)) goto invalid;
    fclose(f);
    return;
invalid:
    memset(out, 0, BP_ROWS * sizeof *out);
    fclose(f);
    if (bp_diag) bp_log("manifest ignored: invalid or other scope");
}

static int bp_cache_mkdir(void) {
    if (mkdir(bp_dir, 0700) == 0 || errno == EEXIST) return 1;
    if (errno != ENOENT) return 0;
    char parent[sizeof bp_dir];
    memcpy(parent, bp_dir, sizeof parent);
    char *slash = strrchr(parent, '/');
    if (!slash || slash == parent) return 0;
    *slash = 0;
    if (mkdir(parent, 0700) != 0 && errno != EEXIST) return 0;
    return mkdir(bp_dir, 0700) == 0 || errno == EEXIST;
}

static void bp_write(const struct bp_row rows[BP_ROWS]) {
    if (!bp_cache_mkdir()) return;
    char tmp[sizeof bp_path + 16];
    snprintf(tmp, sizeof tmp, "%s.tmp.XXXXXX", bp_path);
    int fd = mkstemp(tmp);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(tmp);
        return;
    }
    unsigned count = 0;
    int ok = fprintf(f, "S2A_BUF_PRE_V1\t%s\n", bp_scope) > 0;
    for (size_t i = 0; ok && i < BP_ROWS; ++i) {
        const struct bp_row *r = &rows[i];
        if (!r->bytes || r->blocked) continue;
        ok = fprintf(f, "%llu\t%08x\t%llu\n", (unsigned long long)r->bytes, r->flags,
                     (unsigned long long)r->lead_ns) > 0;
        ++count;
    }
    ok = ok && fflush(f) == 0 && fsync(fd) == 0;
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, bp_path) != 0) {
        unlink(tmp);
        if (bp_diag) bp_log("manifest write failed");
        return;
    }
    int dir = open(bp_dir, O_RDONLY);
    const int durable = dir >= 0 && fsync(dir) == 0;
    if (dir >= 0) close(dir);
    if (bp_diag) bp_log("manifest published rows=%u dir_fsync=%d", count, durable);
}

#ifdef S2A_BUF_PRE_TEST
// 只移动被测票的登记时刻，让真实 60 秒到期逻辑在一次短测试里执行。
void nvn_vk_buf_pre_test_expire(const void *mem) {
    pthread_mutex_lock(&bp_mu);
    struct bp_pool *p = bp_find_locked((uintptr_t)mem, 0);
    if (p && p->state == BP_READY) p->registered_ns = now_ns() - BP_TTL_NS;
    pthread_cond_broadcast(&bp_cv);
    pthread_mutex_unlock(&bp_mu);
}
#endif

static void bp_drop_locked(struct bp_pool *p) {
    nvn_gpu_buf b = p->buf;
    p->buf = NULL;
    p->state = BP_DISPOSING;
    pthread_mutex_unlock(&bp_mu);
    if (b) buf_discard(b);
    pthread_mutex_lock(&bp_mu);
    bp_reserved -= p->held;
    p->held = 0;
    p->state = BP_SPENT;
    pthread_cond_broadcast(&bp_cv);
}

static void *bp_worker(void *unused) {
    (void)unused;
    struct bp_row disk[BP_ROWS] = {0};
    bp_read(disk);
    pthread_mutex_lock(&bp_mu);
    for (size_t i = 0; i < BP_ROWS && disk[i].bytes; ++i) {
        struct bp_row *r = bp_row_locked(disk[i].bytes, disk[i].flags);
        if (r && !r->bytes) *r = disk[i];
        else if (r && r->blocked) bp_dirty = 1;
    }
    if (!bp_stopping)
        for (size_t i = 0; i < BP_POOLS; ++i) bp_schedule_locked(&bp_pools[i]);

    for (;;) {
        struct bp_pool *work = NULL;
        int dropped = 0;
        uint64_t best = UINT64_MAX, next_expiry = UINT64_MAX;
        const uint64_t now = now_ns();
        for (size_t i = 0; i < BP_POOLS; ++i) {
            struct bp_pool *p = &bp_pools[i];
            const uint64_t expires = add_sat(p->registered_ns, BP_TTL_NS);
            if (p->state == BP_READY) {
                if (!p->valid || bp_stopping || now >= expires) {
                    bp_timeline(now >= expires ? "expire" : "discard", p, now);
                    bp_drop_locked(p);
                    dropped = 1;
                    break;
                } else if (expires < next_expiry) next_expiry = expires;
            }
            if (p->state == BP_QUEUED && !bp_stopping) {
                if (now >= expires) {
                    p->state = BP_SPENT;
                    continue;
                }
                const struct bp_row *row = bp_row_locked(p->bytes, p->flags);
                if (row && row->bytes && !row->blocked) {
                    const uint64_t expected = add_sat(p->registered_ns, row->lead_ns);
                    if (expected < best) {
                        work = p;
                        best = expected;
                    }
                }
            }
        }
        if (dropped) continue;
        if (bp_dirty) {
            struct bp_row snapshot[BP_ROWS];
            memcpy(snapshot, bp_rows, sizeof snapshot);
            bp_dirty = 0;
            pthread_mutex_unlock(&bp_mu);
            bp_write(snapshot);
            pthread_mutex_lock(&bp_mu);
            continue;
        }
        if (bp_stopping) break;
        if (work) {
            work->state = BP_ALLOCATING;
            work->policy = buf_memory_policy(0);
            work->begin_ns = now_ns();
            bp_timeline("worker-begin", work, work->begin_ns);
            struct bp_attempt attempt = {.pool = work, .diag = bp_diag};
            pthread_mutex_unlock(&bp_mu);
            nvn_gpu_buf b = NULL;
            nvn_gpu_err err;
            nvn_gpu_rc r = buf_create_storage(work->bytes, NVN_GPU_MEM_SHARED, NULL, work->policy, 0,
                                             &attempt, &b, &err);
            bp_phases("worker-cold", work->token, work->bytes, &attempt, r);
            pthread_mutex_lock(&bp_mu);
            work->buf = b;
            work->finish_ns = now_ns();
            bp_timeline(nvn_gpu_ok(r) ? "worker-end" : "worker-rejected", work, work->finish_ns);
            if (b && work->valid && !bp_stopping && work->finish_ns - work->registered_ns < BP_TTL_NS) {
                work->state = BP_READY;
                bp_timeline("worker-ready", work, work->finish_ns);
                pthread_cond_broadcast(&bp_cv);
            } else {
                if (b) bp_timeline("worker-discard", work, work->finish_ns);
                bp_drop_locked(work);
            }
            continue;
        }
        if (next_expiry != UINT64_MAX) {
            const struct timespec deadline = {.tv_sec = (time_t)(next_expiry / 1000000000),
                                              .tv_nsec = (long)(next_expiry % 1000000000)};
            pthread_cond_timedwait(&bp_cv, &bp_mu, &deadline);
        } else pthread_cond_wait(&bp_cv, &bp_mu);
    }
    bp_running = 0;
    pthread_cond_broadcast(&bp_cv);
    pthread_mutex_unlock(&bp_mu);
    return NULL;
}

void nvn_vk_buf_pre_start(const char *dir, const char *title, const char *content, const char *modules) {
    if (!dir || !title || !*title || !content || !*content || !modules || !*modules ||
        !nvn_plat_flag("nvk_buf_pre", 1)) return;
    pthread_mutex_lock(&bp_mu);
    if (!bp_cv_ready || bp_started || bp_stopping) goto done;
    const int len = snprintf(bp_dir, sizeof bp_dir, "%s", dir);
    if (len <= 0 || (size_t)len >= sizeof bp_dir || bp_dir[0] != '/') goto done;
    snprintf(bp_path, sizeof bp_path, "%s/buf_pre.tsv", bp_dir);
    const VkPhysicalDeviceProperties *prop = &g.dev->properties;
    char uuid[2 * VK_UUID_SIZE + 1];
    for (size_t i = 0; i < VK_UUID_SIZE; ++i) snprintf(uuid + 2 * i, 3, "%02x", prop->pipelineCacheUUID[i]);
    const int scope_len = snprintf(bp_scope, sizeof bp_scope, "%s/%s/%s/%x/%x/%x/%x/%d/%s", title, content, modules,
                                   prop->vendorID, prop->deviceID, prop->driverVersion, prop->apiVersion,
                                   g.dev->transform_feedback_enabled != 0, uuid);
    if (scope_len <= 0 || (size_t)scope_len >= sizeof bp_scope) goto done;
    bp_diag = nvn_plat_flag("nvk_buf_pre_diag", 0) != 0;
    if (pthread_create(&bp_thread, NULL, bp_worker, NULL) == 0) {
        bp_started = bp_running = 1;
        atomic_store_explicit(&bp_active, 1, memory_order_release);
    }
done:
    pthread_mutex_unlock(&bp_mu);
}

void nvn_vk_buf_pre_stop(void) {
    pthread_mutex_lock(&bp_mu);
    bp_stopping = 1;
    if (bp_cv_ready) pthread_cond_broadcast(&bp_cv);
    pthread_mutex_unlock(&bp_mu);
}

static void bp_open(void) {
    pthread_mutex_lock(&bp_mu);
    if (!bp_cv_ready) {
        pthread_condattr_t attr;
        if (pthread_condattr_init(&attr) == 0) {
            if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0)
                bp_cv_ready = pthread_cond_init(&bp_cv, &attr) == 0;
            pthread_condattr_destroy(&attr);
        }
    }
    memset(bp_pools, 0, sizeof bp_pools);
    memset(bp_rows, 0, sizeof bp_rows);
    bp_stopping = bp_dirty = bp_diag = 0;
    bp_reserved = 0;
    pthread_mutex_unlock(&bp_mu);
}

static int bp_stop_until(uint64_t deadline) {
    nvn_vk_buf_pre_stop();
    pthread_mutex_lock(&bp_mu);
    while (bp_running) {
        const uint64_t now = now_ns();
        if (now >= deadline) {
            pthread_mutex_unlock(&bp_mu);
            return 0;
        }
        struct timespec ts;
        deadline_after(&ts, deadline - now);
        pthread_cond_timedwait(&bp_cv, &bp_mu, &ts);
    }
    const int started = bp_started;
    pthread_mutex_unlock(&bp_mu);
    if (started) pthread_join(bp_thread, NULL);
    pthread_mutex_lock(&bp_mu);
    bp_started = 0;
    atomic_store_explicit(&bp_active, 0, memory_order_release);
    pthread_mutex_unlock(&bp_mu);
    return 1;
}

nvn_gpu_rc nvn_vk_buf_pre_mirror_create(const void *mem, uint64_t bytes, uint64_t *proof,
                                        nvn_gpu_buf *out, nvn_gpu_err *err) {
    *proof = 0;
    if (bytes <= BP_MIN || !nvn_vk_buf_pre_enabled())
        return nvn_gpu_buf_create(bytes, NVN_GPU_MEM_SHARED, NULL, out, err);
    *out = NULL;
    const int policy = buf_memory_policy(1);
    uint64_t token = 0;
    pthread_mutex_lock(&bp_mu);
    struct bp_pool *p = bp_find_locked((uintptr_t)mem, 0);
    int waited = 0;
    for (;;) {
        if (bp_stopping) {
            pthread_mutex_unlock(&bp_mu);
            return fail(err, NVN_GPU_E_STOPPED, "buf_pre 正在关闭");
        }
        if (!p || p->addr != (uintptr_t)mem) break;
        if (p->state == BP_READY) {
            if (p->live && p->valid && p->bytes == bytes && p->policy == policy &&
                now_ns() - p->registered_ns < BP_TTL_NS) {
                if (!buf_publish(p->buf)) {
                    pthread_mutex_unlock(&bp_mu);
                    return fail(err, NVN_GPU_E_STOPPED, "buf_pre 领取时后端正在关闭");
                }
                *out = p->buf;
                p->buf = NULL;
                bp_reserved -= p->held;
                p->held = 0;
                p->state = BP_SPENT;
                bp_timeline(waited ? "claim-waited" : "claim-ready", p, bp_diag ? now_ns() : 0);
                pthread_mutex_unlock(&bp_mu);
                return rc(NVN_GPU_OK);
            }
            // 回收完成前仍由 worker 独占，包含换代、过期或内存策略变化。
            bp_cancel_locked(p);
        } else if (p->state != BP_ALLOCATING && p->state != BP_DISPOSING) {
            if (p->live && p->valid && p->bytes == bytes) token = p->token;
            p->state = BP_SPENT;
            bp_timeline(waited ? "fallback-after-wait" : "foreground", p, bp_diag ? now_ns() : 0);
            break;
        }
        if (!waited) bp_timeline("foreground-wait", p, bp_diag ? now_ns() : 0);
        waited = 1;
        pthread_cond_wait(&bp_cv, &bp_mu);
        p = bp_find_locked((uintptr_t)mem, 0);
    }
    struct bp_attempt attempt = {.diag = bp_diag};
    pthread_mutex_unlock(&bp_mu);
    const uint64_t begin = token && bytes < 8 * BP_MIB ? now_ns() : 0;
    nvn_gpu_buf b = NULL;
    nvn_gpu_rc r = buf_create_storage(bytes, NVN_GPU_MEM_SHARED, NULL, policy, 0, &attempt, &b, err);
    const uint64_t elapsed = begin ? now_ns() - begin : 0;
    bp_phases("foreground-cold", token, bytes, &attempt, r);
    if (!nvn_gpu_ok(r)) return r;
    if (!buf_publish(b)) {
        buf_discard(b);
        return fail(err, NVN_GPU_E_STOPPED, "buf_pre 首用时后端正在关闭");
    }
    *out = b;
    if (bytes <= BP_LIMIT && (bytes >= 8 * BP_MIB || elapsed >= 3000000)) *proof = token;
    return r;
}
