// glibc Linux（builder guest）平台层：plat.h 契约的实现。
// 语义参照 android/native/plat_android.c（同一契约的安卓实现）与 ohos/native/tsd_ohos.c
// （运行时探测 pthread 专用槽表偏移的手法，musl 与 glibc 同用）。工具宿主只跑出包期
// 工具模式（Oodle / GLSLC decode），不跑游戏局：窗口预留、信号处理、TSD 槽表三件事够用。
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../../platform/plat.h"
#include "../../runtime/src/native.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

// ---- 时钟 / 页 ----

size_t plat_page_size(void) {
    long pg = sysconf(_SC_PAGESIZE);
    return pg > 0 ? (size_t)pg : 0;
}

uint64_t plat_now_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// ---- VM ----

static int plat_native_prot(uint32_t prot, int *out) {
    if (prot & ~(uint32_t)(PLAT_PROT_READ | PLAT_PROT_WRITE | PLAT_PROT_EXEC)) return EINVAL;
    int p = PROT_NONE;
    if (prot & PLAT_PROT_READ) p |= PROT_READ;
    if (prot & PLAT_PROT_WRITE) p |= PROT_WRITE;
    if (prot & PLAT_PROT_EXEC) p |= PROT_EXEC;
    *out = p;
    return 0;
}

// 在 limit 之下找一块 alignment 对齐的 size 保留区（MAP_NORESERVE，只占地址）。
// 口径与 vawin_android.inc 的用法一致：size = 窗口大小、alignment = 1 GB、limit = 1<<39。
int plat_vm_reserve(size_t size, size_t alignment, uint64_t limit, void **out) {
    if (!out || !size || !alignment || (alignment & (alignment - 1))) return EINVAL;
    uint64_t step = alignment < (1ull << 30) ? alignment : 1ull << 30;
    for (uint64_t base = step; base + size <= limit; base += step) {
        void *p = mmap((void *)(uintptr_t)base, size, PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
        if (p != MAP_FAILED) { *out = p; return 0; }
    }
    // 固定地址扫不动（窗口被占）就交给内核挑（在 limit 之内由调用方校验，同安卓契约的「返回不符即红」）
    void *p = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return errno ? errno : ENOMEM;
    if ((uint64_t)(uintptr_t)p + size > limit) { munmap(p, size); return ENOMEM; }
    *out = p;
    return 0;
}

int plat_vm_protect(void *addr, size_t size, uint32_t prot) {
    if (!addr || !size) return EINVAL;
    size_t pg = plat_page_size();
    if (!pg || ((uintptr_t)addr & (pg - 1)) || (size % pg)) return EINVAL;
    int p;
    int e = plat_native_prot(prot, &p);
    if (e) return e;
    return mprotect(addr, size, p) ? errno : 0;
}

int plat_vm_alias(void *dst, const void *src, size_t size, uint32_t prot) {
    if (!dst || !src || !size || dst == src) return EINVAL;
    size_t pg = plat_page_size();
    if (!pg) return ENOTSUP;
    if (((uintptr_t)dst & (pg - 1)) || ((uintptr_t)src & (pg - 1)) || (size % pg)) return EINVAL;
    int p;
    int e = plat_native_prot(prot, &p);
    if (e) return e;
#if defined(MREMAP_FIXED)
    void *r = mremap((void *)src, 0, size, MREMAP_MAYMOVE | MREMAP_FIXED, dst);
    if (r == MAP_FAILED) return errno ? errno : EIO;
    e = plat_vm_protect(dst, size, prot);
    if (e) { void *q = mmap(dst, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0); if (q != dst) e = EIO; }
    return e;
#else
    (void)p;
    return ENOTSUP;
#endif
}

// 地址布局：安卓款产物按 runtime/platform/layout_android.inc 的口径算（svc_mem.c
// layout_prepare 无条件先调 plat_layout_override，回 ENOTSUP 才走苹果路径——这里给 0 让
// 安卓分支的键页 / 布局语义成立）。
#include "android/native/runtime/platform/layout_android.inc"
int plat_layout_override(const char *npdm, uint32_t as_type, uint64_t sysres,
                         uint64_t program_id, uint64_t window_base, uint64_t window_size,
                         struct s2a_layout *out, uint64_t *need, char *detail, size_t detail_size) {
    if (!npdm || !out || !need || !detail || !detail_size) return EINVAL;
    char path[1100]; snprintf(path, sizeof path, "%s", npdm);
    char *slash = strrchr(path, '/');
    snprintf(slash ? slash + 1 : path, sizeof path - (size_t)(slash ? slash + 1 - path : 0), "addr_need.tsv");
    s2a_layout_requirements req; const char *why = NULL;
    if (s2a_android_layout_requirements_read(path, program_id, &req, &why) < 0) {
        snprintf(detail, detail_size, "%s", why ? why : "读取地址需求失败"); return EINVAL;
    }
    if (s2a_android_layout_split(&req, 0, &why, detail, detail_size) < 0) {   // 失败时 detail 里是具体数字，接在原因后面
        char nums[256]; snprintf(nums, sizeof nums, "%s", detail);
        snprintf(detail, detail_size, "%s%s%s", why ? why : "地址预算无效", nums[0] ? "：" : "", nums); return EINVAL;
    }
    *need = s2a_android_layout_need(as_type, sysres, &req);
    int rc = s2a_android_layout_compute(as_type, sysres, &req, window_base, window_size, out);
    if (rc) { snprintf(detail, detail_size, "地址布局失败：%d", rc); return EINVAL; }
    return 0;
}

// ---- TSD（glibc pthread 专用槽表，运行时探测，手法同 ohos/native/tsd_ohos.c）----
// glibc：tpidr_el0 指向 struct pthread；pthread_setspecific 写进 TCB 内偏移固定的一张
// 槽表（二段 specific 的块指针表，键 < 32 全在第一块）。偏移随 glibc 版本变，不写死：拿一个真
// pthread_key 写标记、在 TP 附近扫出唯一匹配（两张不同线程上偏移一致才认）。
// 汇编侧（plat_asm.h S2A_TOOL_HOST_LINUX 腿）按 g_s2a_tsdoff 同一偏移取基址，两边必须一致。
__attribute__((visibility("hidden"))) int64_t g_s2a_tsdoff;

static int64_t g_tsd_table_off;
static int g_tsd_ready;
static long g_key_limit;

static uintptr_t thread_pointer(void) {
    uintptr_t p;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(p));
    return p;
}

// 可读性探测走内核 write()（EFAULT 才安全，直接解引用扫到哨兵页会 SIGSEGV），同 tsd_ohos.c 的做法
static int read_word(int pipefd[2], uintptr_t addr, uintptr_t *out) {
    ssize_t n;
    do { n = write(pipefd[1], (const void *)addr, sizeof *out); } while (n < 0 && errno == EINTR);
    if (n < 0) return errno;
    if (n != sizeof *out) {
        unsigned char drain[sizeof *out];
        if (n > 0) (void)read(pipefd[0], drain, (size_t)n);
        return EIO;
    }
    size_t got = 0;
    while (got < sizeof *out) {
        do { n = read(pipefd[0], (char *)out + got, sizeof *out - got); } while (n < 0 && errno == EINTR);
        if (n <= 0) return n < 0 ? errno : EIO;
        got += (size_t)n;
    }
    return 0;
}

static int probe_thread(pthread_key_t key, int64_t *out) {
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC)) return errno ? errno : EIO;
    uintptr_t marker1 = (uintptr_t)&probe_thread, marker2 = (uintptr_t)&g_tsd_table_off;
    if (pthread_setspecific(key, (void *)marker1)) { close(pipefd[0]); close(pipefd[1]); return errno ? errno : EIO; }
    uintptr_t tp = thread_pointer();
    // glibc 的 specific 在 struct pthread 里：扫 [TP-1 页, TP+16KB)，8 字节步进。
    //   命中的应是二段槽表块的指针（glibc 二级 specific；键 < 32 全在第一块），槽 = 块 + key*8
    int64_t found = 0; int matches = 0;
    for (int64_t off = -4096; off <= 16384; off += 8) {
        uintptr_t table, value;
        if (read_word(pipefd, tp + (uintptr_t)off, &table)) continue;
        if (table < 4096 || (table & (sizeof(uintptr_t) - 1))) continue;
        uintptr_t slot = table + (uint64_t)key * sizeof(uintptr_t);
        if (read_word(pipefd, slot, &value) || value != marker1) continue;
        if (pthread_setspecific(key, (void *)marker2)) break;
        if (!read_word(pipefd, slot, &value) && value == marker2) { matches++; found = off; }
        if (pthread_setspecific(key, (void *)marker1)) break;
    }
    int clear_error = pthread_setspecific(key, NULL);
    close(pipefd[0]); close(pipefd[1]);
    if (matches != 1 || found < 0) return ENOTSUP;
    if (clear_error) return clear_error;
    *out = found;
    return 0;
}

struct probe_work { pthread_key_t key; int error; int64_t offset; };
static void *probe_worker(void *opaque) {
    struct probe_work *work = opaque;
    work->error = probe_thread(work->key, &work->offset);
    return NULL;
}

static void tsd_initialize(void) {
    long limit = sysconf(_SC_THREAD_KEYS_MAX);
    if (limit <= 0) { g_tsd_ready = -1; return; }
    g_key_limit = limit;
    pthread_key_t key;
    if (pthread_key_create(&key, NULL)) { g_tsd_ready = -1; return; }
    int64_t first = 0;
    int e = probe_thread(key, &first);
    if (!e) {
        struct probe_work work = {.key = key, .error = 0, .offset = 0};
        pthread_t worker;
        if (!pthread_create(&worker, NULL, probe_worker, &work)) {
            pthread_join(worker, NULL);
            if (work.error || work.offset != first) e = ENOTSUP; else e = 0;
        } else e = ENOTSUP;
    }
    pthread_key_delete(key);
    g_tsd_table_off = e ? 0 : first;
    g_s2a_tsdoff = g_tsd_table_off;   // 汇编腿（plat_asm.h）读同一个偏移
    g_tsd_ready = e ? -1 : 1;
}

int plat_tsd_init(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, tsd_initialize);
    return g_tsd_ready == 1 ? 0 : ENOTSUP;
}

uint64_t plat_tsd_base(void) {
    if (plat_tsd_init()) return 0;
    return thread_pointer() + (uintptr_t)g_tsd_table_off - 8;   // 逻辑基址 = 槽表 - 8（ohos 同口径）；汇编腿同式
}

int plat_tsd_offset(uint32_t key, uint64_t *out) {
    if (!out) return EINVAL;
    if (plat_tsd_init() || key >= (uint32_t)g_key_limit) return ENOTSUP;
    if (key >= 32) return ENOTSUP;   // glibc 二级 specific：键 ≥ 32 落别的槽表块，工具宿主的键全部 < 32
    *out = ((uint64_t)key + 1) * sizeof(uintptr_t);   // 与 ohos 同口径：0 号槽留给核心，逻辑槽 = (key+1)*8
    return 0;
}

// ---- 信号 / 线程 ----

int plat_fault_install(int sig, void (*fn)(int, siginfo_t *, void *), unsigned flags) {
    if (!fn || sig <= 0) return EINVAL;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = fn;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    if (flags & PLAT_FAULT_RESTART) sa.sa_flags |= SA_RESTART;
    sigemptyset(&sa.sa_mask);
    return sigaction(sig, &sa, NULL) ? errno : 0;
}

int plat_fault_altstack_init(void) {
    size_t sz = 1u << 20;   // SIGSTKSZ 在部分 glibc 上是运行时值，直接给 1 MB
    void *p = malloc(sz);
    if (!p) return ENOMEM;
    stack_t ss = {.ss_sp = p, .ss_size = sz, .ss_flags = 0};
    return sigaltstack(&ss, NULL) ? errno : 0;
}

void plat_fault_altstack_set_mem(void *(*alloc)(size_t), void (*release)(void *, size_t)) { (void)alloc; (void)release; }
void plat_fault_altstack_free(void) {}

int plat_thread_stack_bounds(uintptr_t *low, uintptr_t *high) {
    if (!low || !high) return EINVAL;
    pthread_attr_t attr;
    int e = pthread_getattr_np(pthread_self(), &attr);
    if (e) return e;
    void *addr = NULL; size_t size = 0;
    e = pthread_attr_getstack(&attr, &addr, &size);
    pthread_attr_destroy(&attr);
    if (e) return e;
    if (!addr || !size) return EINVAL;
    *low = (uintptr_t)addr;
    *high = *low + size;
    return 0;
}

int plat_thread_self(plat_thread_t *out) {
    if (!out) return EINVAL;
    uintptr_t self = (uintptr_t)pthread_self();
    if (!self) return EIO;
    *out = (plat_thread_t)self;
    return 0;
}

// 工具宿主用不到的面（宿主 API / 日志队列 / 尾部映射）：同安卓诊断口径给缺省
int plat_thread_qos(int cls) { (void)cls; return ENOTSUP; }
int plat_thread_realtime(uint64_t a, uint64_t b, uint64_t c) { (void)a; (void)b; (void)c; return ENOTSUP; }
int plat_sleep_until(uint64_t deadline_ns) {
    if (!deadline_ns) return EINVAL;
    struct timespec deadline = {.tv_sec = (time_t)(deadline_ns / 1000000000ull), .tv_nsec = (long)(deadline_ns % 1000000000ull)};
    for (;;) {
        int rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL);
        if (rc == EINTR) continue;
        return rc;
    }
}
void plat_log_write(int level, const char *utf8) { (void)level; (void)utf8; }   // 日志走 s2a_logcon（runtime 侧），plat_log 只安卓用

// ---- 客体内存直读直写（工具宿主里游戏代码 / 数据就在本进程地址空间，直接访问）----
// 安卓的 plat_guest_* 走 checked access（fault 兜底）是因为窗口有文件后备；这里窗口全匿名，
// 装载期已映射，直接解引用。plat_mem_read32 / write32 供诊断 / fps 页用，同口径。
int plat_mem_read32(uint64_t addr, uint32_t *value) {
    if (!value) return EINVAL;
    *value = *(const volatile uint32_t *)(uintptr_t)addr;
    return 0;
}
int plat_mem_write32(uint64_t addr, uint32_t value) {
    *(volatile uint32_t *)(uintptr_t)addr = value;
    return 0;
}
uint8_t plat_guest_load8(uint64_t addr) { return *(const volatile uint8_t *)(uintptr_t)addr; }
uint32_t plat_guest_load32(uint64_t addr) { return *(const volatile uint32_t *)(uintptr_t)addr; }
uint64_t plat_guest_load64(uint64_t addr) { return *(const volatile uint64_t *)(uintptr_t)addr; }
void plat_guest_store32(uint64_t addr, uint32_t value) { *(volatile uint32_t *)(uintptr_t)addr = value; }
int plat_thread_name(const char *name) { return pthread_setname_np(pthread_self(), name); }
