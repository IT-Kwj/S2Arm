// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors

#ifndef GWP_TEST_SOURCE
#define GWP_TEST_SOURCE "rp_buf.c"
#endif
#include GWP_TEST_SOURCE

#include <sched.h>
#include <stdatomic.h>

enum { ANCHOR, REPLACED, CHURN, POOL_COUNT, POOL_BYTES = 4096 };
enum { READERS = 2, CHURN_ROUNDS = 512, OLD_OFF = 128, NEW_OFF = 512, WRITE_LEN = 16 };
static _Alignas(POOL_BYTES) uint8_t pools[POOL_COUNT][POOL_BYTES];
static _Atomic size_t pool_sizes[POOL_COUNT];
static _Atomic unsigned first_flag_reads, phase, seen[READERS];
static _Atomic int stop;
static int flag_override = 1;
static pthread_mutex_t copy_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t copy_cv = PTHREAD_COND_INITIALIZER;
static int copied_half, resume_copy;

static uint64_t address(unsigned pool, size_t offset) {
    return (uintptr_t)pools[pool] + offset;
}

static void check(int ok, const char *why) {
    if (ok) return;
    fprintf(stderr, "【红】%s\n", why);
    abort();
}

// 只替代池表和后端。本夹具经过生产代码的登记、发布、查询、锁外回写和池注销。
int rp_pool_find(uint64_t addr, uint64_t len, const uint8_t **mem, uint64_t *size) {
    for (unsigned i = 0; i < POOL_COUNT; i++) {
        const uint64_t base = address(i, 0);
        const uint64_t bytes = atomic_load_explicit(&pool_sizes[i], memory_order_acquire);
        if (addr < base || addr - base >= bytes || len > bytes - (addr - base)) continue;
        if (mem) *mem = pools[i];
        if (size) *size = bytes;
        return 1;
    }
    return 0;
}
int nvn_plat_flag(const char *name, int dflt) {
    if (strcmp(name, "nvk_gwp_seq")) return dflt;
    if (flag_override != 1) return flag_override < 0 ? dflt : flag_override;
    // 两个读者都进入首次刷新再放行。测试同步不用 happens-before 掩盖旧缓存的竞争。
    atomic_fetch_add_explicit(&first_flag_reads, 1, memory_order_relaxed);
    while (atomic_load_explicit(&first_flag_reads, memory_order_relaxed) < READERS) sched_yield();
    return 1;
}
void nvn_plat_log(int level, const char *cls, const char *msg) {
    (void)cls;
    if (level == NVN_PLAT_LOG_RED) check(0, msg);
}
uint64_t nvn_unimpl(const char *cls, const char *name, const void *site) {
    (void)cls; (void)site;
    check(0, name);
    return 0;
}
void rp_perf_add(int index, uint64_t value) { (void)index; (void)value; }
uint64_t rp_sub_serial(void) { return 1; }
uint64_t rp_sub_fence(void) { return 1; }
int rp_fence_done(uint64_t f) { (void)f; return 1; }   // #3009 起 mirror_pick 查上一提交是否做完；本夹具不换镜像
nvn_gpu_rc nvn_gpu_buf_create(uint64_t bytes, int mem, const void *init, nvn_gpu_buf *out, nvn_gpu_err *err) {
    (void)mem; (void)init; (void)err;
    *out = calloc(1, (size_t)bytes);
    check(*out != NULL, "分配宿主镜像");
    return (nvn_gpu_rc){NVN_GPU_OK};
}
void nvn_gpu_buf_release(nvn_gpu_buf buf, nvn_gpu_retired_fn retired, void *user) {
    (void)retired; (void)user;
    free(buf);
}
uint8_t *nvn_gpu_buf_cpu(nvn_gpu_buf buf) { return (uint8_t *)buf; }
void nvn_gpu_caps_get(nvn_gpu_caps *caps) { memset(caps, 0, sizeof *caps); }
void rp_test_pool_gone(void) {}
void rp_test_land_copy(void *dst, const void *src, size_t len) {
    const size_t half = len / 2;
    memcpy(dst, src, half);
    pthread_mutex_lock(&copy_mu);
    copied_half = 1;
    pthread_cond_broadcast(&copy_cv);
    while (!resume_copy) pthread_cond_wait(&copy_cv, &copy_mu);
    pthread_mutex_unlock(&copy_mu);
    memcpy((uint8_t *)dst + half, (const uint8_t *)src + half, len - half);
}

static uint64_t note(unsigned pool, size_t offset) {
    uint64_t key = 0;
    const uint64_t id = rp_buf_gpu_write_note(address(pool, offset), WRITE_LEN, &key);
    check(id && key == address(pool, 0), "写回登记的池和记录号");
    return id;
}

static int pending(unsigned pool, size_t offset) {
    return rp_buf_gpu_pending(address(pool, offset), WRITE_LEN);
}

struct reader { unsigned index, checks; };

static void *read_pending(void *arg) {
    struct reader *r = arg;
    unsigned last = 0;
    while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
        check(pending(ANCHOR, OLD_OFF), "已发布锚池在换表期间不能假阴");
        const unsigned current = atomic_load_explicit(&phase, memory_order_acquire);
        if (current > last) {
            const int old_pending = current == 1 || current == 2 || current == 4;
            check(pending(REPLACED, OLD_OFF) == old_pending, "入表、锁外拷或撤表的旧区间");
            check(pending(REPLACED, NEW_OFF) == (current == 6), "同址换池后只认新写入区间");
            last = current;
            atomic_store_explicit(&seen[r->index], current, memory_order_release);
        }
        r->checks++;
    }
    return NULL;
}

static void expect_phase(unsigned expected) {
    atomic_store_explicit(&phase, expected, memory_order_release);
    for (unsigned i = 0; i < READERS; i++)
        while (atomic_load_explicit(&seen[i], memory_order_acquire) != expected) sched_yield();
}

static void *land(void *arg) {
    uint8_t staged[WRITE_LEN];
    memset(staged, 0xc7, sizeof staged);
    rp_buf_gpu_write_land_from(address(REPLACED, 0), *(const uint64_t *)arg, 1, staged);
    return NULL;
}

int main(void) {
    for (unsigned i = 0; i < POOL_COUNT; i++) atomic_store(&pool_sizes[i], POOL_BYTES);
    note(ANCHOR, OLD_OFF);
    uint64_t id = note(REPLACED, OLD_OFF);
    pthread_t th[READERS], land_thread;
    struct reader readers[READERS] = {0};
    for (unsigned i = 0; i < READERS; i++) {
        readers[i].index = i;
        check(pthread_create(&th[i], NULL, read_pending, &readers[i]) == 0, "启动读线程");
    }
    expect_phase(1);   // 已发布旧池写入。
    check(pthread_create(&land_thread, NULL, land, &id) == 0, "启动回写线程");
    pthread_mutex_lock(&copy_mu);
    while (!copied_half) pthread_cond_wait(&copy_cv, &copy_mu);
    pthread_mutex_unlock(&copy_mu);
    check(pools[REPLACED][OLD_OFF] == 0xc7 && pools[REPLACED][OLD_OFF + WRITE_LEN - 1] == 0, "最后一次锁外回写只拷了一半");
    expect_phase(2);
    pthread_mutex_lock(&copy_mu);
    resume_copy = 1;
    pthread_cond_broadcast(&copy_cv);
    pthread_mutex_unlock(&copy_mu);
    check(pthread_join(land_thread, NULL) == 0, "回写线程收尾");
    check(pools[REPLACED][OLD_OFF + WRITE_LEN - 1] == 0xc7, "回写收尾字节已落地");
    expect_phase(3);   // 最后一笔回写完成，撤下活动池。
    note(REPLACED, OLD_OFF);
    expect_phase(4);
    atomic_store(&pool_sizes[REPLACED], 0);
    rp_buf_pool_gone(pools[REPLACED]);   // 撤掉还有登记的旧池，再用同址注册短池。
    atomic_store(&pool_sizes[REPLACED], POOL_BYTES / 2);
    expect_phase(5);
    note(REPLACED, NEW_OFF);
    expect_phase(6);
    for (unsigned i = 0; i < CHURN_ROUNDS; i++) {
        const uint64_t churn = note(CHURN, OLD_OFF);
        rp_buf_gpu_write_land(address(CHURN, 0), churn, 0);
    }
    atomic_store_explicit(&stop, 1, memory_order_relaxed);
    unsigned checks = 0;
    for (unsigned i = 0; i < READERS; i++) {
        check(pthread_join(th[i], NULL) == 0, "读线程收尾");
        checks += readers[i].checks;
    }

    // 固定发布者停在奇数序号。两个序号即使相等，也必须走回锁内判定。
    pthread_mutex_lock(&g_bmu);
    const unsigned seq = __atomic_load_n(&g_actr_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&g_actr_seq, seq + 1, __ATOMIC_RELAXED);
    check(actr_any(address(ANCHOR, OLD_OFF), WRITE_LEN) == -1, "奇数快照必须回退");
    __atomic_store_n(&g_actr_seq, seq + 2, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_bmu);
    check(__atomic_load_n(&rp_gwp_seq_hits, __ATOMIC_RELAXED) != 0, "已走到无锁快照");
    flag_override = 0;
    rp_gwp_seq_test_reset();
    check(actr_any(address(ANCHOR, OLD_OFF), WRITE_LEN) == -1, "调试关闭必须走原锁路");
    check(pending(ANCHOR, OLD_OFF), "关闭时仍须命中已发布写入");
    flag_override = -1;
    rp_gwp_seq_test_reset();
    check(actr_any(address(ANCHOR, OLD_OFF), WRITE_LEN) == -1, "宿主缺省仍关闭");
    rp_buf_reset();
    printf("✓ t_gwp_seq_concurrent：%d 读者，6 个发布阶段，%d 次活动表增删，%u 次锚池命中，0 假阴\n",
           READERS, CHURN_ROUNDS * 2, checks);
    return 0;
}
