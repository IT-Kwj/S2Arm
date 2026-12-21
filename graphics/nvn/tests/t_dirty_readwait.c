// 回写读时等（graphics/nvn/gfx/nvn/nvn_dirty.c nvn_dirty_rw_*）单测：真的 PROT_NONE、真的缺页，期望值手算，不由被测实现推出。
// 场景：跨帧重叠放行时，GPU 还没落地的线性回写目标所在页先加读保护；游戏代码读到那页 → 在缺页里等那次提交落地再重执行，
//   读到的是落地后的值；宿主普通读写也等，完成回调走稳定别名；等过上限报红后继续等——宁可慢，不静默读到旧值。
#include "../gfx/nvn/nvn_dirty.h"
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include "s2a_direct_host.h"
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static int (*g_hook)(void *, int, void *);
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc)) { g_hook = fn; }
static void (*g_prep)(void *, size_t);
void dm_guest_write_prep_register(void (*fn)(void *addr, size_t len)) { g_prep = fn; }
void dm_log(const char *fmt, ...) { (void)fmt; }

void s2a_track_set_write_prep(void (*fn)(uint64_t, uint64_t)) { (void)fn; }
// 写跟踪读前入口的桩（本测不链 graphics/track）：同 track.c，按登记的 land 钩子转
static void (*g_land_prep)(const void *, size_t);
void s2a_guest_land_hooks_register(void (*prep)(const void *, size_t), void (*drop)(const void *, size_t)) { (void)drop; g_land_prep = prep; }
void s2a_guest_read_prep(uint64_t a, uint64_t n) { if (g_land_prep && n) g_land_prep((const void *)(uintptr_t)a, (size_t)n); }
static int g_guest = 1;   // 1 = 缺页算游戏代码（要等），0 = 宿主代码
struct module; struct module *module_of(const void *p) { (void)p; return g_guest ? (struct module *)1 : 0; }

static volatile int g_done;
static _Atomic int removing, checked, removed;
void nvn_dirty_reset_session(void);
extern int (*nvn_dirty_mp_hook)(void *addr, size_t len, int prot);
// 换底插队：done_stub 在销池的等待里（表锁已放）就地换底，造「等待期间同址代号变了」的交错，不靠时序碰运气
static uint64_t g_swap_fence; static size_t g_swap_n; static int g_in_swap;
static void *g_a_for_swap(void);
static void *remove_pool(void *mem) {
    atomic_store(&removing, 1);
    nvn_dirty_remove_range(mem);
    atomic_store(&removed, 1);
    return NULL;
}
static int done_stub(uint64_t f) {
    if (f == 105 && atomic_load(&removing)) atomic_store(&checked, 1);
    if (g_swap_fence && f == g_swap_fence) {
        if (!g_in_swap) { g_in_swap = 1; nvn_dirty_replace_range(g_a_for_swap(), g_swap_n); g_in_swap = 0; g_swap_fence = 0; }
        return 1;
    }
    return __atomic_load_n(&g_done, __ATOMIC_ACQUIRE); }

static volatile int g_is_write;
static void on_sig(int s, siginfo_t *si, void *uc) { if (g_hook && g_hook(si->si_addr, g_is_write, uc)) return; signal(s, SIG_DFL); }

static int fails;
#define CK(c, ...) do { if (!(c)) { fails++; printf("✗ "); printf(__VA_ARGS__); printf("\n"); fflush(stdout); } } while (0)

static uint64_t now_us(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000; }

// 同一个文件映射两次：a 交给写跟踪（会被 PROT_NONE），b 当「GPU 写」的通道（写 b 不碰 a 的页保护，物理页是同一份）
static uint8_t *g_a, *g_b;
static void *g_a_for_swap(void) { return g_a; }
static uint8_t *g_big_a = MAP_FAILED, *g_big_b = MAP_FAILED;   // ⑦ 的 5000 页范围与它的别名
static int g_maps, g_reuse;
static uintptr_t g_fail_pg;   // 改保护失败注入：只拒这一页变可写
static int fail_hook(void *a, size_t len, int prot) { (void)len; if ((uintptr_t)a == g_fail_pg && (prot & PROT_WRITE)) { errno = ENOMEM; return 1; } return 0; }
static _Atomic int g_scoped_done;
static void *remove_in_scope(void *p) {   // 完成线程 / 持回放锁的作用域里销池：不能空转
    nvn_dirty_rw_nowait(1);
    nvn_dirty_remove_range(p);
    nvn_dirty_rw_nowait(-1);
    atomic_store(&g_scoped_done, 1);
    return NULL;
}
void *dm_dirty_alias_map(void *p, size_t n) {
    ++g_maps;
    nvn_dirty_rw_land(0);   // 回调重取表锁，若仍持锁会被外层超时截住
    if (g_reuse) {
        g_reuse = 0;
        nvn_dirty_remove_range(p);
        nvn_dirty_add_range(p, n);
    }
    return p == g_a ? g_b : p == g_big_a ? g_big_b : NULL;
}
static int g_unmaps;
void dm_dirty_alias_unmap(void *p, size_t n, uintptr_t base) {
    (void)n;
    nvn_dirty_rw_land(0);   // 平台解映射重入时不得持槽表锁
    CK(p == g_b && base == (uintptr_t)g_a, "释放正确别名");
    g_unmaps++;
}
static int map_twice(size_t n) {
    char path[] = "/tmp/t_dirty_readwait_XXXXXX";
    int fd = mkstemp(path); if (fd < 0) return 0; unlink(path);
    if (ftruncate(fd, (off_t)n)) { close(fd); return 0; }
    g_a = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    g_b = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return g_a && g_a != MAP_FAILED && g_b && g_b != MAP_FAILED;
}
struct thr_arg { long delay_us; uint8_t *b; size_t off; uint8_t val; };
static void *land_after(void *p) {   // 「GPU 落地」：延迟写 b（另一份映射），然后发布完成序号
    struct thr_arg *a = p;
    struct timespec ts = {a->delay_us / 1000000, (a->delay_us % 1000000) * 1000};
    nvn_dirty_rw_nowait(1);
    uint8_t *alias = nvn_dirty_rw_alias(g_a + a->off, 1);
    CK(alias == a->b + a->off, "完成线程须取稳定别名");
    nanosleep(&ts, NULL);
    *alias = a->val;
    nvn_dirty_rw_written(g_a + a->off, 1);
    nvn_dirty_rw_nowait(-1);
    __atomic_store_n(&g_done, 1, __ATOMIC_RELEASE);
    nvn_dirty_rw_land(100);
    return NULL;
}
static void note_write(void *user, uintptr_t a, uintptr_t b) {
    if (a == (uintptr_t)g_a + 64 && b == a + 1) ++*(int *)user;
}
static uint64_t st(int i) { uint64_t v[NVN_DIRTY_RW_ST_N]; nvn_dirty_rw_stats(v); return v[i]; }

int main(void) {
    struct sigaction sa = {0}; sa.sa_sigaction = on_sig; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
    const size_t pg = (size_t)getpagesize(), n = 8 * pg;
    CK(map_twice(n), "两次映射同一文件（GPU 写通道）");
    if (fails) return 1;
    nvn_dirty_rw_configure(dm_dirty_alias_map, dm_dirty_alias_unmap);
    s2a_guest_read_prep_register(nvn_dirty_rw_prep);
    nvn_dirty_rw_enable(done_stub);
    CK(nvn_dirty_log_configure(1), "启用写日志");
    nvn_dirty_add_range(g_a, n);
    CK(g_maps == 0, "登记池不扫描映射表");
    const void *span = nvn_dirty_span(g_a, n);
    uint64_t ident = 0, cursor = 0, stamp = nvn_dirty_now();
    CK(nvn_dirty_log_open(span, &ident, &cursor), "打开写日志");
    // ① 游戏代码读到还没落地的回写目标：缺页里等到落地，读到落地后的值（改前：页没被保护，直接读到旧值 0）
    __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
    g_guest = 1; g_is_write = 0;
    nvn_dirty_rw_nowait(1);
    CK(nvn_dirty_rw_alias(g_a, 1) == g_a, "初次武装前借用原地址");
    nvn_dirty_rw_nowait(-1);
    CK(nvn_dirty_rw_arm(g_a + 64, 64, 7) == 1, "武装 64 字节（跟踪范围内）");
    { pthread_t th; struct thr_arg a = {20000, g_b, 64, 0xAB}; pthread_create(&th, NULL, land_after, &a);
      const uint64_t t0 = now_us(); volatile uint8_t v = g_a[64]; const uint64_t us = now_us() - t0;
      pthread_join(th, NULL);
      CK(v == 0xAB, "游戏读到落地后的值（实得 %#x）", (unsigned)v);
      CK(us >= 15000, "等到落地才重执行（等了 %llu 微秒，期望 ≥ 15000）", (unsigned long long)us);
      CK(st(NVN_DIRTY_RW_ARM) == 1 && st(NVN_DIRTY_RW_WAIT_N) == 1 && st(NVN_DIRTY_RW_TIMEOUT) == 0, "读数：武装 %llu、真等 %llu、超时 %llu（期望 1 / 1 / 0）", (unsigned long long)st(NVN_DIRTY_RW_ARM), (unsigned long long)st(NVN_DIRTY_RW_WAIT_N), (unsigned long long)st(NVN_DIRTY_RW_TIMEOUT)); }
    int logged = 0;
    CK(nvn_dirty_since_span(span, g_a + 64, 1, stamp) &&
       nvn_dirty_log_read(span, ident, &cursor, note_write, &logged) && logged == 1,
       "别名写更新原地址写代号、last 和日志");
    CK(g_maps == 1, "首次武装仅建一次别名");
    // 普通宿主读者也必须等，不能把完成线程的豁免给所有宿主。
    g_done = 0; g_guest = 0;
    CK(nvn_dirty_rw_arm(g_a + 128, 64, 9), "宿主读前武装");
    { pthread_t th; struct thr_arg a = {20000, g_b, 128, 0x5A}; pthread_create(&th, NULL, land_after, &a);
      volatile uint8_t v = g_a[128]; pthread_join(th, NULL);
      CK(v == 0x5A, "宿主读到 %#x，期望 0x5A", v); }
    // ③ 等过上限（100 毫秒）：报红、继续等，落地后重执行读到新值——不静默读旧值
    __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
    g_guest = 1;
    CK(nvn_dirty_rw_arm(g_a + 192, 64, 11) == 1, "武装第三块");
    { const uint64_t to0 = st(NVN_DIRTY_RW_TIMEOUT);
      pthread_t th; struct thr_arg a = {200000, g_b, 192, 0xC3}; pthread_create(&th, NULL, land_after, &a);
      const uint64_t t0 = now_us(); volatile uint8_t v = g_a[192]; const uint64_t us = now_us() - t0;
      pthread_join(th, NULL);
      CK(v == 0xC3, "超时之后仍然读到落地后的值（实得 %#x）", (unsigned)v);
      CK(us >= 150000, "一直等到落地（等了 %llu 微秒，期望 ≥ 150000）", (unsigned long long)us);
      CK(st(NVN_DIRTY_RW_TIMEOUT) == to0 + 1, "超时读数 +1（报红并继续等）"); }
    // ④ 不在跟踪范围：武装失败（调用方据此改成放行前等那一笔）
    { uint8_t *o = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
      CK(!nvn_dirty_rw_arm(o, 64, 13), "没登记的内存：武装返回 0");
      nvn_dirty_add_range(o, pg);
      CK(!nvn_dirty_rw_arm(o, 64, 13), "无别名的私页：武装返回 0");
      nvn_dirty_remove_range(o); munmap(o, pg); }
    // ⑤ 这次提交落地：land(fence) 解除它的陷阱，页恢复可读写
    __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
    CK(nvn_dirty_rw_arm(g_a, 64, 15) == 1, "武装第四块");
    nvn_dirty_rw_land(15);
    g_a[0] = 0x77;
    CK(g_a[0] == 0x77, "落地解除后写入不缺页");
    // 在完成线程已取写地址、尚未写值时读写同一页。旧路径先解防。
    for (int wr = 0; wr <= 2; wr++) {
        g_done = 0; g_is_write = !!wr;
        size_t off = 2 * pg + wr;
        CK(nvn_dirty_rw_arm(g_a + off, 1, 17), "武装回写目标");
        pthread_t th; struct thr_arg a = {20000, g_b, off, 0xCD};
        pthread_create(&th, NULL, land_after, &a);
        if (wr) { if (wr == 2 && g_prep) g_prep(g_a + off, 1); g_a[off] = 0xAB; }
        volatile uint8_t v = g_a[off]; pthread_join(th, NULL);
        if (wr) CK(g_a[off] == 0xAB, "客体写被覆盖，实得 %#x", g_a[off]);
        else CK(v == 0xCD, "读到旧值 %#x", v);
    }
    g_done = 0; g_is_write = 0;
    CK(nvn_dirty_rw_arm(g_a + pg, 2 * pg, 19), "武装页 1–2");
    (void)nvn_dirty_rw_arm(g_a + 2 * pg, 2 * pg, 20);
    { pthread_t th; struct thr_arg a = {20000, g_b, pg, 0xDE}; pthread_create(&th, NULL, land_after, &a);
      volatile uint8_t v = g_a[pg]; pthread_join(th, NULL);
      CK(v == 0xDE, "重叠后页 1 提前解除，实得 %#x", v); }
    g_done = 0;
    CK(nvn_dirty_rw_arm(g_a + 4 * pg, 1, 21), "武装系统调用源");
    { int fd[2]; if (pipe(fd)) return 1;
      CK(write(fd[1], g_a + 4 * pg, 1) == -1 && errno == EFAULT, "负对照，未准备的系统调用应 EFAULT");
      pthread_t th; struct thr_arg a = {20000, g_b, 4 * pg, 0xEF}; pthread_create(&th, NULL, land_after, &a);
      s2a_guest_read_prep((uintptr_t)g_a + 4 * pg, 1);
      uint8_t v = 0;
      CK(write(fd[1], g_a + 4 * pg, 1) == 1 && read(fd[0], &v, 1) == 1 && v == 0xEF, "读前准备后内核应读到新值");
      pthread_join(th, NULL); close(fd[0]); close(fd[1]); }
    g_done = 0;
    nvn_dirty_set_chunk_pages(4);
    nvn_dirty_protect(g_a + 5 * pg, pg);
    CK(nvn_dirty_rw_arm(g_a + 6 * pg, 1, 22), "预留同块相邻页");
    g_prep(g_a + 5 * pg, 1);
    nvn_dirty_protect(g_a + 7 * pg, 1);
    nvn_dirty_rw_nowait(1);
    uint8_t *neighbor = nvn_dirty_rw_alias(g_a + 6 * pg + 1, 1);
    CK(neighbor == g_b + 6 * pg + 1 && !*neighbor, "持锁读同页相邻字节用别名");
    nvn_dirty_rw_nowait(-1);
    { pthread_t th; struct thr_arg a = {20000, g_b, 6 * pg, 0x76}; pthread_create(&th, NULL, land_after, &a);
      volatile uint8_t v = g_a[6 * pg]; pthread_join(th, NULL);
      CK(v == 0x76, "邻页解防、重保护不得撤销保留页"); }
    CK(!st(NVN_DIRTY_RW_HOST), "RW_LOCKED_FAULT 必须为 0");
    g_done = 0;
    CK(nvn_dirty_rw_arm(g_a, 1, 105), "销毁前再武装");
    // 销毁与最后一次写回交错：销毁不能提前摘掉别名、暴露旧页或持表锁等回调。
    pthread_t destroy;
    if (pthread_create(&destroy, NULL, remove_pool, g_a)) return 1;
    while (!atomic_load(&checked) && !atomic_load(&removed)) sched_yield();
    CK(!atomic_load(&removed), "池在回写落地前已销毁");
    nvn_dirty_rw_land(100);
    CK(!g_unmaps, "尚未到 105，不可提前释放");
    nvn_dirty_rw_nowait(1);
    uint8_t *out = nvn_dirty_rw_alias(g_a, 1);
    CK(out == g_b, "销毁中的写回仍须借到旧别名");
    if (out == g_b) { *out = 0xDB; nvn_dirty_rw_written(g_a, 1); }
    nvn_dirty_rw_land(105);
    pthread_join(destroy, NULL);
    CK(g_a[0] == 0xDB, "池归还时必须看到最终内容");
    CK(!g_hook(g_a, 0, NULL), "已销毁池的地址不能吞掉无关读故障");
    CK(!g_unmaps, "别名借用期间不可释放");
    nvn_dirty_rw_nowait(-1);
    CK(g_unmaps == 1, "最后一个借用者退出时应释放别名");
    nvn_dirty_rw_land(106);
    CK(g_unmaps == 1, "别名释放一次");
    nvn_dirty_add_range(g_a, n);
    g_reuse = 1;
    CK(!nvn_dirty_rw_arm(g_a, 1, 107) && g_unmaps == 2, "建别名时槽被复用，不能装回旧别名");
    CK(nvn_dirty_rw_arm(g_a, 1, 108) && nvn_dirty_rw_arm(g_a + 1, 1, 109), "同页两次武装");
    nvn_dirty_rw_nowait(1);
    uint8_t *used = nvn_dirty_rw_alias(g_a, 1);
    *used = 0xB1; nvn_dirty_rw_written(g_a, 1);
    nvn_dirty_rw_nowait(-1);
    nvn_dirty_rw_land(108);
    { int fd[2]; if (pipe(fd)) return 1;
      CK(write(fd[1], g_a, 1) == -1 && errno == EFAULT, "N1 完成后仍受 N2 保护");
      close(fd[0]); close(fd[1]); }
    nvn_dirty_rw_land(109);
    CK(g_a[0] == 0xB1 && !st(NVN_DIRTY_RW_HOST), "完成回调没有持锁缺页");
    // 每页一槽：八页占到此前没用过的高号槽，land 必须扫到每一个武装槽、按栅栏分批解除；低号槽放出后再武装，
    //   新武装占回低号槽，高号槽里的旧武装照样要被扫到。探测：write() 从受保护页取数据得 EFAULT，不进缺页、不改读数
    { int fd[2]; if (pipe(fd)) return 1;
      const uint64_t host0 = st(NVN_DIRTY_RW_HOST);
      int ok = 1, open4 = 1, shut4 = 1;
      g_done = 0;
      for (int k = 0; k < 8; k++) ok &= nvn_dirty_rw_arm(g_a + k * pg, 1, 120 + (uint64_t)k);
      CK(ok, "八页各占一槽武装");
      nvn_dirty_rw_land(123);
      for (int k = 0; k < 4; k++) open4 &= write(fd[1], g_a + k * pg, 1) == 1;
      for (int k = 4; k < 8; k++) shut4 &= write(fd[1], g_a + k * pg, 1) == -1 && errno == EFAULT;
      CK(open4 && shut4, "land 扫到每个武装槽：120..123 解除，124..127 仍受保护");
      ok = 1; open4 = 1; shut4 = 1;
      for (int k = 0; k < 4; k++) ok &= nvn_dirty_rw_arm(g_a + k * pg, 1, 130 + (uint64_t)k);
      CK(ok, "低号槽放出后再武装");
      nvn_dirty_rw_land(127);
      for (int k = 0; k < 4; k++) shut4 &= write(fd[1], g_a + k * pg, 1) == -1 && errno == EFAULT;
      for (int k = 4; k < 8; k++) open4 &= write(fd[1], g_a + k * pg, 1) == 1;
      CK(open4 && shut4, "高号槽里的旧武装照样被 land 扫到：124..127 解除，130..133 仍受保护");
      nvn_dirty_rw_land(133);
      open4 = 1;
      for (int k = 0; k < 8; k++) open4 &= write(fd[1], g_a + k * pg, 1) == 1;
      CK(open4 && st(NVN_DIRTY_RW_HOST) == host0, "全部解除，探测不计宿主误触");
      close(fd[0]); close(fd[1]);
      if (fails) { printf("✗ t_dirty_readwait：%d 处不符（槽扫描没解干净，后面的销毁会一直等，就此退出）\n", fails); return 1; } }
    // 多个池覆盖同页时，不能让任一登记独占页保护。
    nvn_dirty_add_range(g_a + 128, pg);
    CK(!nvn_dirty_rw_arm(g_a + 5, 1, 110), "重叠池必须退回真等");
    nvn_dirty_rw_land(110);   // 即使负对照错误地武装，也要让销毁走到终点
    nvn_dirty_remove_range(g_a + 128);
    // 故障钩子负对照：故意不借别名，不能让同页保护失效。
    CK(nvn_dirty_rw_arm(g_a, 1, 111), "负对照武装");
    nvn_dirty_rw_nowait(1);
    CK(!g_hook(g_a, 0, NULL), "持锁误读不得吃掉故障");
    nvn_dirty_rw_nowait(-1);
    { int fd[2]; if (pipe(fd)) return 1;
      CK(write(fd[1], g_a, 1) == -1 && errno == EFAULT, "持锁误读不能解除保护");
      close(fd[0]); close(fd[1]); }
    CK(st(NVN_DIRTY_RW_HOST) == 1, "负对照应只命中一次");
    nvn_dirty_rw_land(111);
    nvn_dirty_remove_range(g_a);
    CK(g_unmaps == 3, "已落地别名在移除时回收");
    // 收局时还有借用者：退役别名的旧栅栏要归零，否则新会话栅栏从小数重来，旧别名和背板引用一直不放
    nvn_dirty_add_range(g_a, n);
    g_done = 0;
    { const int maps0 = g_maps; CK(nvn_dirty_rw_arm(g_a + 3 * pg, 1, 300) && g_maps == maps0 + 1, "收局前武装（新池建别名，建了 %d 次）", g_maps - maps0); }
    nvn_dirty_rw_nowait(1);
    nvn_dirty_reset_session();
    CK(g_unmaps == 3, "收局时别名借用期间不可释放");
    nvn_dirty_rw_nowait(-1);
    CK(g_unmaps == 4, "收局后最后一个借用者退出即释放旧会话别名（实得释放 %d 次，期望 4）", g_unmaps);
    munmap(g_a, n); munmap(g_b, n);
    // 新映射接着测（收局留下的 PROT_NONE 随旧映射一起没了）
    CK(map_twice(n), "重建映射");
    nvn_dirty_add_range(g_a, n);
    // 刚解除的页：写缺页在路上要重执行；过了窗口的真写故障（页被别处改成只读）要交还，不能永远重执行
    g_done = 0;
    CK(nvn_dirty_rw_arm(g_a + 3 * pg, 1, 400), "武装页 3");
    nvn_dirty_rw_land(400);
    mprotect(g_a + 3 * pg, pg, PROT_READ);
    CK(g_hook(g_a + 3 * pg, 1, NULL), "刚解除的页写缺页重执行");
    { struct timespec ts = {0, 150 * 1000000}; nanosleep(&ts, NULL); }
    CK(!g_hook(g_a + 3 * pg, 1, NULL), "过了窗口的真写故障交还故障处理器（不无限重执行）");
    mprotect(g_a + 3 * pg, pg, PROT_READ | PROT_WRITE);
    // 解除时改保护失败：缺页不能重执行（会无限缺页），交还故障处理器
    g_done = 0;
    CK(nvn_dirty_rw_arm(g_a + 4 * pg, 1, 410), "武装页 4");
    g_done = 1;
    g_fail_pg = (uintptr_t)g_a + 4 * pg; nvn_dirty_mp_hook = fail_hook;
    CK(!g_hook(g_a + 4 * pg, 0, NULL), "解除失败交还故障处理器");
    nvn_dirty_mp_hook = NULL; g_fail_pg = 0;
    nvn_dirty_rw_land(410);
    { int fd[2]; if (pipe(fd)) return 1;
      CK(write(fd[1], g_a + 4 * pg, 1) == 1, "注入撤掉后 land 照常解除");
      close(fd[0]); close(fd[1]); }
    // 作用域内销池：等不了回写落地，报红强拆后返回（改前空转）
    g_done = 0;
    CK(nvn_dirty_rw_arm(g_a + 5 * pg, 1, 420), "武装页 5");
    { pthread_t th; if (pthread_create(&th, NULL, remove_in_scope, g_a)) return 1;
      for (int i = 0; i < 2000 && !atomic_load(&g_scoped_done); i++) { struct timespec ts = {0, 1000000}; nanosleep(&ts, NULL); }
      CK(atomic_load(&g_scoped_done), "作用域内销池在 2 秒内返回");
      if (!atomic_load(&g_scoped_done)) { printf("✗ t_dirty_readwait：%d 处不符（作用域内销池空转，就此退出）\n", fails); fflush(stdout); _exit(1); }
      pthread_join(th, NULL);
      CK(!nvn_dirty_tracked(g_a, n), "作用域内销池已摘掉跟踪");
      int fd[2]; if (pipe(fd)) return 1;
      CK(write(fd[1], g_a + 5 * pg, 1) == 1, "强拆后页可读");
      close(fd[0]); close(fd[1]); }
    nvn_dirty_rw_land(420);
    // 销池等待期间同址换底（代号变）：醒来要按池对象重找再删，不能静默跳过
    nvn_dirty_add_range(g_a, n);
    g_done = 0;
    CK(nvn_dirty_rw_arm(g_a + 6 * pg, 1, 500), "武装页 6");
    g_swap_n = n; g_swap_fence = 500;
    nvn_dirty_remove_range(g_a);
    CK(!g_swap_fence, "换底确实插在销池等待里");
    CK(!nvn_dirty_tracked(g_a, n), "等待期间换底后销池仍摘掉跟踪");
    nvn_dirty_rw_land(500);
    // ⑦ #3348：一局武装过的不同页超过 4096 之后，宿主线程读到「刚被别人解除」的页（缺页已在路上、查槽表时槽已空）仍要重执行，不能崩。
    //   模拟：新开一段 5000 页的跟踪范围（同一文件映射两次，第二份当别名），逐页武装再落地解除；每次解除后立刻按「缺页已在路上」
    //   直接调缺页处理（宿主代码），期望每次都返回 1。期望值按规则手写：5000 次全是 1。
    //   另核：从没武装过、被别的机制设成不可访问的跟踪页 → 返回 0（当下不可读，交原路径，不吞真崩溃）；跟踪范围外的可读地址 → 返回 0
    {
        const int np = 5000; const size_t bn = (size_t)np * pg + pg;
        char path[] = "/tmp/t_dirty_readwait_big_XXXXXX"; int fd = mkstemp(path);
        if (fd >= 0) { unlink(path); if (ftruncate(fd, (off_t)bn)) { close(fd); fd = -1; } }
        g_big_a = fd < 0 ? MAP_FAILED : mmap(NULL, bn, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        g_big_b = fd < 0 ? MAP_FAILED : mmap(NULL, bn, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (fd >= 0) close(fd);
        CK(g_big_a != MAP_FAILED && g_big_b != MAP_FAILED, "5000 页跟踪范围");
        if (g_big_a != MAP_FAILED && g_big_b != MAP_FAILED) {
            nvn_dirty_add_range(g_big_a, bn);
            g_guest = 0; int handled = 0, armed = 0; int first_bad = -1;
            for (int i = 0; i < np; i++) {
                __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
                const uint64_t f = 100000u + (uint64_t)i;
                if (nvn_dirty_rw_arm(g_big_a + (size_t)i * pg, 64, f) != 1) continue;
                armed++;
                __atomic_store_n(&g_done, 1, __ATOMIC_RELEASE);
                nvn_dirty_rw_land(f);   // 别的线程解除了；本线程的读缺页「已在路上」
                if (g_hook && g_hook(g_big_a + (size_t)i * pg + 8, 0, NULL) == 1) handled++; else if (first_bad < 0) first_bad = i;
            }
            CK(armed == np, "逐页武装 %d / %d", armed, np);
            CK(handled == np, "刚解除的页上的宿主读缺页：%d / %d 次当过期缺页重执行（第一次没认出在第 %d 页，期望全认出）", handled, np, first_bad);
            uint8_t *never = g_big_a + (size_t)np * pg;   // 范围最后一页：从没武装过
            mprotect(never, pg, PROT_NONE);
            {   // 交原路径之前具名报一次现场（RW_FAULT_UNREADABLE：地址、池、本页登记），分支计数与最近缺页地址跟着走。截 fd 2 读红行
                const uint64_t u0 = st(NVN_DIRTY_RW_UNREADABLE), o0 = st(NVN_DIRTY_RW_OTHER), f0 = st(NVN_DIRTY_RW_FAULT);
                int lp[2]; char red[2048] = {0}; const int saved = dup(2);
                if (pipe(lp) == 0) { fcntl(lp[0], F_SETFL, O_NONBLOCK); fflush(stderr); dup2(lp[1], 2); }
                CK(g_hook && g_hook(never, 0, NULL) == 0, "从没武装过的不可访问页：缺页处理返回 0（交原路径）");
                CK(g_hook && g_hook(never + 8, 0, NULL) == 0, "同页再缺一次：照样交原路径");
                fflush(stderr); dup2(saved, 2); close(saved); close(lp[1]);
                const ssize_t rn = read(lp[0], red, sizeof red - 1); close(lp[0]); if (rn > 0) red[rn] = 0;
                char want[64]; snprintf(want, sizeof want, "addr=%p ", (void *)never);
                CK(strstr(red, "RW_FAULT_UNREADABLE") && strstr(red, want) && strstr(red, "映射在（无读权限）") && strstr(red, "live=1") && strstr(red, "state=") && !strstr(strstr(red, "RW_FAULT_UNREADABLE") + 1, "RW_FAULT_UNREADABLE"),
                   "具名红行只报一次、带地址 %s、映射在（无读权限）、池活着（实得：%s）", want, red);
                {   // 看门现场那一行带上同样的计数
                    int dp[2]; char dump[2048] = {0}; const int sv = dup(2);
                    if (pipe(dp) == 0) { fcntl(dp[0], F_SETFL, O_NONBLOCK); fflush(stderr); dup2(dp[1], 2); }
                    nvn_dirty_rw_stall_dump();
                    fflush(stderr); dup2(sv, 2); close(sv); close(dp[1]);
                    const ssize_t dn = read(dp[0], dump, sizeof dump - 1); close(dp[0]); if (dn > 0) dump[dn] = 0;
                    char wantn[64]; snprintf(wantn, sizeof wantn, "跟踪范围里不可读 %llu", (unsigned long long)st(NVN_DIRTY_RW_UNREADABLE));
                    CK(strstr(dump, "看门现场") && strstr(dump, wantn), "看门现场一行带「%s」（实得：%s）", wantn, dump);
                }
                CK(st(NVN_DIRTY_RW_UNREADABLE) == u0 + 2 && st(NVN_DIRTY_RW_OTHER) == o0 && st(NVN_DIRTY_RW_FAULT) == f0 + 2 && st(NVN_DIRTY_RW_LAST_ADDR) == (uint64_t)(uintptr_t)(never + 8),
                   "分支计数：跟踪范围里不可读 +%llu（期望 +2）、不归这里 +%llu（期望 +0）、缺页 +%llu（期望 +2），最近缺页 %#llx（期望 %p）",
                   (unsigned long long)(st(NVN_DIRTY_RW_UNREADABLE) - u0), (unsigned long long)(st(NVN_DIRTY_RW_OTHER) - o0), (unsigned long long)(st(NVN_DIRTY_RW_FAULT) - f0),
                   (unsigned long long)st(NVN_DIRTY_RW_LAST_ADDR), (void *)(never + 8));
            }
            mprotect(never, pg, PROT_READ | PROT_WRITE);
            uint8_t *outside = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);   // 可读、但不在任何跟踪范围：不是我们的缺页
            { const uint64_t o0 = st(NVN_DIRTY_RW_OTHER), u0 = st(NVN_DIRTY_RW_UNREADABLE);
              CK(g_hook && g_hook(outside, 0, NULL) == 0, "跟踪范围外的地址：缺页处理返回 0（不吞别处的缺页）");
              CK(st(NVN_DIRTY_RW_OTHER) == o0 + 1 && st(NVN_DIRTY_RW_UNREADABLE) == u0, "跟踪范围外：记「不归这里」、不报不可读"); }
            munmap(outside, pg);
            g_guest = 1;
        }
    }
    munmap(g_a, n); munmap(g_b, n);
    if (fails) { printf("✗ t_dirty_readwait：%d 处不符\n", fails); return 1; }
    printf("✓ t_dirty_readwait：同页保护、宿主读写、别名回收，正常路径 RW_LOCKED_FAULT=0，误读负对照 1；武装过 5000 页后刚解除的页仍认作过期缺页\n");
    return 0;
}
