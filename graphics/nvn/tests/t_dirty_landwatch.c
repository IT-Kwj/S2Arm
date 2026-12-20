// GPU 写完不主动落回的贴图窗口：读陷阱（nvn_dirty.c nvn_dirty_lw_*，#2560）单测。真的 PROT_NONE、真的缺页；期望值手写，不由被测实现推出。
// 「落回线程」由本文件扮演：被叫醒 → 取请求 → 睡一段（模拟读回 + 重排）→ 经别名写进新内容 → 解除。
// 要证的：游戏代码（含指针直读）绝不先读到旧内容；没人读时一次都不落；写跟踪给同一页加 / 解保护不会把陷阱顺带解掉；
//   系统调用读之前先落；宿主代码等得到就等、等不到到上限放行；直连层自己查内容不触发；映射被改掉时段内不碰、段外恢复。
#include "../gfx/nvn/nvn_dirty.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <time.h>
#include <unistd.h>
static int (*g_hook)(void *, int, void *);
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc)) { g_hook = fn; }
static void (*g_prep)(void *, size_t);
void dm_guest_write_prep_register(void (*fn)(void *addr, size_t len)) { g_prep = fn; }
void dm_log(const char *fmt, ...) { (void)fmt; }
static volatile int g_guest = 1;
struct module; struct module *module_of(const void *p) { (void)p; return g_guest ? (struct module *)1 : 0; }
static void on_sig(int s, siginfo_t *si, void *uc) {
    int w = (((ucontext_t *)uc)->uc_mcontext->__es.__esr >> 6) & 1;   // ESR.WnR
    if (g_hook && g_hook(si->si_addr, w, uc)) return;
    signal(s, SIG_DFL); }
static int fails, checks;
#define CK(c, ...) do { checks++; if (!(c)) { fails++; printf("✗ "); printf(__VA_ARGS__); printf("\n"); fflush(stdout); } } while (0)
static uint64_t now_us(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000; }
static void ms(int n) { struct timespec t = {n / 1000, (n % 1000) * 1000000L}; nanosleep(&t, NULL); }
static uint8_t *g_m; static size_t pg;
static volatile int g_poke, g_stop, g_served, g_hold, g_delay = 20, g_last_ev; static uintptr_t g_tlo, g_thi; static struct { uint64_t id; size_t off, len; uint8_t v; } g_win[16];
static __thread int t_backend; static int g_held; static volatile int g_busy;
static void poke(void) { __atomic_store_n(&g_poke, 1, __ATOMIC_RELEASE); }
static int backend(void) { return t_backend; }
static void *lander(void *u) { (void)u; t_backend = 1;
    while (!g_stop) { uint64_t id; int ev; if (g_hold || !__atomic_exchange_n(&g_poke, 0, __ATOMIC_ACQ_REL)) { ms(1); continue; }
        g_busy = 1;
        while (nvn_dirty_lw_take(&id, &ev, &g_tlo, &g_thi)) { g_last_ev = ev; ms(g_delay);
            for (int i = 0; i < 16; i++) if (g_win[i].id == id) for (size_t o = 0; o < g_win[i].len; o += pg) { uint8_t *h = (uint8_t *)nvn_dirty_lw_host(g_m + g_win[i].off + o); if (h) memset(h, g_win[i].v, pg); }
            g_served++; nvn_dirty_lw_release(id); }
        g_busy = 0; }
    return NULL; }
static uint64_t st(int i) { uint64_t v[NVN_LW_ST_N]; nvn_dirty_lw_stats(v); return v[i]; }
// 宿主代码等落回有上限（nvn_dirty.c LW_HOST_CAP_US = 100 毫秒），到点按设计放行、解除。本文件扮演的落回线程每毫秒轮询一次、每次落要睡 g_delay，
//   整机忙时可能超过上限（整机约 10 核忙时 ⑧ 红过一次：读到 0x11 0x11，强制落回 150 毫秒可复现）——那不是被测代码错，是走了另一支设计内的路。
//   宿主路径的判据因此分两支：没放行 → 原判据；放行了 → 核放行的行为，并等迟到的那次落完（不让它算进下一条）。lg0 = 进这条前的放行次数
static int let_go(uint64_t lg0) {
    if (st(NVN_LW_LETGO) == lg0) return 0;
    for (int i = 0; i < 5000 && (g_busy || __atomic_load_n(&g_poke, __ATOMIC_ACQUIRE)); i++) ms(1);
    printf("（整机忙：落回线程超过宿主上限 100 毫秒，这一条走放行分支）\n"); fflush(stdout); return 1; }
static void arm(int w, uint64_t id, size_t off, size_t len, uint8_t v) { g_win[w].id = id; g_win[w].off = off; g_win[w].len = len; g_win[w].v = v; }
int main(void) {
    struct sigaction sa = {0}; sa.sa_sigaction = on_sig; sa.sa_flags = SA_SIGINFO; sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
    pg = (size_t)getpagesize(); const size_t n = 64 * pg;
    g_m = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0); if (g_m == MAP_FAILED) return 1;
    memset(g_m, 0x11, n); nvn_dirty_add_range(g_m, n);
    CK(nvn_dirty_lw_arm(g_m, pg, 1) == 0, "⓪ 没启用：武装返回 0");
    nvn_dirty_lw_enable(poke, backend);
    pthread_t th; pthread_create(&th, NULL, lander, NULL);
    // ① 游戏指针直读：等落完，读到新内容 0xA1；落了 1 次。负对照：先读没武装的页，立即得旧内容 0x11、不落
    { volatile uint8_t v0 = g_m[40 * pg]; CK(v0 == 0x11 && g_served == 0, "① 负对照：没武装的页照读旧值 %#x、落 %d 次", v0, g_served);
      arm(0, 10, 0, 4 * pg, 0xA1); CK(nvn_dirty_lw_arm(g_m, 4 * pg, 10) == 1, "① 武装 4 页");
      ms(60); CK(g_served == 0, "① 没人读：60 毫秒里落回 %d 次（期望 0）", g_served);
      uint64_t t0 = now_us(); volatile uint8_t v = g_m[2 * pg + 5]; uint64_t us = now_us() - t0;
      CK(v == 0xA1, "① 指针直读到落回后的内容（%#x，期望 0xa1）", v); CK(us >= 15000, "① 当场等了 %llu 微秒（期望 ≥ 15000）", (unsigned long long)us);
      CK(g_served == 1 && g_last_ev == NVN_LW_EV_READ && st(NVN_LW_READ) == 1, "① 落 1 次、来由 = 游戏读（得 %d 次、%d）", g_served, g_last_ev);
      CK(g_tlo == (uintptr_t)g_m + 2 * pg && g_thi == g_tlo + pg, "① 碰到的是第 2 页一页（得 %zd..%zd）", (ssize_t)(g_tlo - (uintptr_t)g_m) / (ssize_t)pg, (ssize_t)(g_thi - (uintptr_t)g_m) / (ssize_t)pg);
      CK(g_m[0] == 0xA1 && g_m[3 * pg] == 0xA1 && g_served == 1, "① 同一段别的页一并落好、不再落"); g_m[0] = 1; CK(g_m[0] == 1, "① 解除后可写"); }
    // ② 两条线程同时读同一段：都读到新内容，只落一次
    { arm(0, 20, 0, 4 * pg, 0xB2); CK(nvn_dirty_lw_arm(g_m, 4 * pg, 20) == 1, "② 武装"); int s0 = g_served;
      extern void *rd2(void *); static uint8_t *pp; pp = g_m + 3 * pg; pthread_t t2; pthread_create(&t2, NULL, rd2, pp); volatile uint8_t v = g_m[7]; void *r; pthread_join(t2, &r);
      CK(v == 0xB2 && (uintptr_t)r == 0xB2 && g_served == s0 + 1, "② 两线程读到 %#x / %#lx（期望 0xb2）、落 %d 次（期望 1）", v, (unsigned long)(uintptr_t)r, g_served - s0); }
    // ③ 写跟踪给盖着陷阱的页加写保护、再解：陷阱还在，随后的读仍等落回。负对照 = 去掉 mp() 里跳过陷阱那段 → 这里读到旧内容
    { arm(0, 30, 8 * pg, 4 * pg, 0xC3); memset(g_m + 8 * pg, 0x22, 4 * pg); CK(nvn_dirty_lw_arm(g_m + 8 * pg, 4 * pg, 30) == 1, "③ 武装");
      nvn_dirty_protect(g_m + 6 * pg, 8 * pg); CK(nvn_dirty_lw_armed(30), "③ 加写保护后陷阱还在");
      CK(g_m[6 * pg] == 0x11, "③ 陷阱两侧的页可读"); volatile uint8_t v = g_m[9 * pg]; CK(v == 0xC3, "③ 加写保护后再读：%#x（期望 0xc3）", v);
      g_m[9 * pg] = 0x33; CK(g_m[9 * pg] == 0x33, "③ 解除后页是写跟踪的只读态，写入照常缺页放开"); }
    // ④ 系统调用读（写管道）：不先准备 → EFAULT（负对照，证明这条路真会漏）；先调读前准备 → 写出去的是落回后的内容
    { int fd[2]; CK(!pipe(fd), "④ 管道"); arm(0, 40, 16 * pg, pg, 0xD4); CK(nvn_dirty_lw_arm(g_m + 16 * pg, pg, 40) == 1, "④ 武装");
      errno = 0; ssize_t w = write(fd[1], g_m + 16 * pg, 16); CK(w < 0 && errno == EFAULT, "④ 负对照：不准备直接交给系统调用 → %zd / errno %d（期望 -1 / EFAULT）", w, errno);
      nvn_dirty_lw_read_prep(g_m + 16 * pg, 16); w = write(fd[1], g_m + 16 * pg, 16); uint8_t b[16] = {0}; ssize_t r = read(fd[0], b, 16);
      CK(w == 16 && r == 16 && b[0] == 0xD4 && b[15] == 0xD4, "④ 准备后系统调用写出 %zd 字节、内容 %#x（期望 16、0xd4）", w, b[0]); close(fd[0]); close(fd[1]); }
    // ④' 存档那条路：落回还没做完（落回线程卡住 2.3 秒，超过宿主代码的上限 100 毫秒、也超过原来服务读的上限 2 秒）→ 一直等，pwrite 写出去的是新内容、不报错
    { char path[] = "/tmp/t_landwatch.XXXXXX"; int fd = mkstemp(path); CK(fd >= 0, "④' 临时文件"); unlink(path); g_delay = 2300; arm(0, 41, 17 * pg, pg, 0xD5); CK(nvn_dirty_lw_arm(g_m + 17 * pg, pg, 41) == 1, "④' 武装");
      nvn_dirty_lw_read_prep(g_m + 17 * pg, pg); g_delay = 20; errno = 0; ssize_t w = pwrite(fd, g_m + 17 * pg, pg, 0); int er = errno; uint8_t b[2] = {0}; ssize_t a = pread(fd, b, 1, 0), z = pread(fd, b + 1, 1, (off_t)pg - 1);
      CK(w == (ssize_t)pg && a == 1 && z == 1 && b[0] == 0xD5 && b[1] == 0xD5, "④' pwrite 写出 %zd 字节、errno %d、首尾 %#x %#x（期望 %zu、0xd5 0xd5）", w, er, b[0], b[1], pg);
      // 服务还拿着这段视图（没再取满 16 段）：不许又设陷阱，系统调用照样成功；别处照常能设；取满 16 段后这里又能设
      arm(0, 42, 17 * pg, pg, 0xD6); int n0 = nvn_dirty_lw_arm(g_m + 17 * pg, pg, 42); w = pwrite(fd, g_m + 17 * pg, 16, 0); CK(!n0 && w == 16, "④' 服务拿着时：设陷阱 %d（期望 0）、pwrite %zd（期望 16）", n0, w);
      arm(1, 43, 18 * pg, pg, 0xD7); CK(nvn_dirty_lw_arm(g_m + 18 * pg, pg, 43) == 1, "④' 没被拿着的页照常能设"); volatile uint8_t v = g_m[18 * pg]; CK(v == 0xD7, "④' 读到 %#x（期望 0xd7）", v);
      for (int i = 0; i < 16; i++) nvn_dirty_lw_read_prep(g_m + 60 * pg + i, 1);
      CK(nvn_dirty_lw_arm(g_m + 17 * pg, pg, 42) == 1, "④' 用完（又取了 16 段）后能设"); v = g_m[17 * pg]; CK(v == 0xD6, "④' 读到 %#x（期望 0xd6）", v); close(fd); }
    // ④'' 别的线程拿着也算；线程退出就放
    { extern void *hold_th(void *); static uint8_t *pp; pp = g_m + 19 * pg; pthread_t t2; pthread_create(&t2, NULL, hold_th, pp); while (!__atomic_load_n(&g_held, __ATOMIC_ACQUIRE)) ms(1);
      int n0 = nvn_dirty_lw_arm(pp, pg, 44); __atomic_store_n(&g_held, 2, __ATOMIC_RELEASE); pthread_join(t2, NULL); arm(0, 44, 19 * pg, pg, 0xD8); int n1 = nvn_dirty_lw_arm(pp, pg, 44); volatile uint8_t v = *pp;
      CK(!n0 && n1 == 1 && v == 0xD8, "④'' 别的线程拿着 %d（期望 0）、它退出后 %d（期望 1）、读到 %#x（期望 0xd8）", n0, n1, v); }
    // ⑤ 宿主代码直接碰：落得完就等到新内容；落回线程卡住（拿着锁的宿主线程）→ 到上限 100 毫秒放行、记一次超时
    { g_guest = 0; uint64_t lg0 = st(NVN_LW_LETGO); arm(0, 50, 20 * pg, pg, 0xE5); CK(nvn_dirty_lw_arm(g_m + 20 * pg, pg, 50) == 1, "⑤ 武装"); volatile uint8_t v = g_m[20 * pg];
      if (!let_go(lg0)) CK(v == 0xE5, "⑤ 宿主碰：等到新内容 %#x（期望 0xe5）", v);
      else CK((v == 0x11 || v == 0xE5) && !nvn_dirty_lw_armed(50), "⑤ 宿主碰、超上限放行：读到 %#x（旧 0x11 或新 0xe5）、已解除", v);
      uint64_t to0 = st(NVN_LW_TIMEOUT); g_hold = 1; ms(5); arm(0, 51, 21 * pg, pg, 0xE6); CK(nvn_dirty_lw_arm(g_m + 21 * pg, pg, 51) == 1, "⑤ 武装（落回线程卡住）"); uint64_t t0 = now_us(); v = g_m[21 * pg]; uint64_t us = now_us() - t0;
      CK(v == 0x11 && us >= 95000 && us < 1000000 && st(NVN_LW_TIMEOUT) - to0 == 1, "⑤ 到上限放行：%#x、%llu 微秒、超时 %llu 次", v, (unsigned long long)us, (unsigned long long)(st(NVN_LW_TIMEOUT) - to0));
      g_hold = 0; g_guest = 1; ms(30); }
    // ⑥ 直连层自己查内容：走别名，读到的是现在内存里的旧内容、不触发落回
    { int s0 = g_served; arm(0, 60, 24 * pg, 2 * pg, 0xF6); CK(nvn_dirty_lw_arm(g_m + 24 * pg, 2 * pg, 60) == 1, "⑥ 武装"); const uint8_t *h = nvn_dirty_lw_host(g_m + 25 * pg + 3);
      CK(h && h != g_m + 25 * pg + 3 && *h == 0x11 && !nvn_dirty_lw_host(g_m + 26 * pg) && !nvn_dirty_lw_host(g_m + 24 * pg - 1), "⑥ 段内有别名、段外没有");
      CK(nvn_dirty_lw_end((uintptr_t)g_m + 24 * pg + 9) == (uintptr_t)g_m + 26 * pg && !nvn_dirty_lw_end((uintptr_t)g_m + 26 * pg), "⑥ 段末尾"); ms(30); CK(g_served == s0 && nvn_dirty_lw_armed(60), "⑥ 不触发落回、陷阱还在"); }
    // ⑥' 直连层自己的线程直接碰到：不等、不落，只解除（图形层下一帧重新设）
    { g_guest = 0; t_backend = 1; arm(0, 65, 28 * pg, pg, 0xF7); int s0 = g_served; CK(nvn_dirty_lw_arm(g_m + 28 * pg, pg, 65) == 1, "⑥' 武装"); uint64_t t0 = now_us(); volatile uint8_t v = g_m[28 * pg]; uint64_t us = now_us() - t0; t_backend = 0; g_guest = 1;
      CK(v == 0x11 && us < 15000 && g_served == s0 && st(NVN_LW_SELF) == 1 && !nvn_dirty_lw_armed(65), "⑥' 读到 %#x、%llu 微秒、落 %d 次", v, (unsigned long long)us, g_served - s0); }
    // ⑦ 并段：新段盖住旧段 → 旧的并进来，一直有保护；只部分重叠 → 拒绝
    { CK(nvn_dirty_lw_arm(g_m + 25 * pg, 2 * pg, 70) == 0, "⑦ 部分重叠：拒绝"); arm(0, 71, 23 * pg, 5 * pg, 0x77); CK(nvn_dirty_lw_arm(g_m + 23 * pg, 5 * pg, 71) == 1 && !nvn_dirty_lw_armed(60), "⑦ 大段并入小段");
      volatile uint8_t v = g_m[24 * pg]; CK(v == 0x77, "⑦ 读并入的部分：%#x（期望 0x77）", v); }
    // ⑧ 宿主写前通知（别的线程、只写一部分）：先落完，没写到的部分是 GPU 的内容；直连层自己写前只解除、不等
    { arm(0, 80, 30 * pg, 2 * pg, 0x88); CK(nvn_dirty_lw_arm(g_m + 30 * pg, 2 * pg, 80) == 1, "⑧ 武装"); int s0 = g_served; uint64_t lg0 = st(NVN_LW_LETGO); g_prep(g_m + 30 * pg, 4); g_m[30 * pg] = 9;
      if (!let_go(lg0)) CK(g_m[30 * pg] == 9 && g_m[30 * pg + 4] == 0x88 && g_m[31 * pg] == 0x88 && g_served == s0 + 1, "⑧ 写前先落：%#x %#x（期望 0x88）", g_m[30 * pg + 4], g_m[31 * pg]);
      else CK(g_m[30 * pg] == 9 && !nvn_dirty_lw_armed(80), "⑧ 写前超上限放行：已解除，宿主写的字节 %#x（期望 9，迟到的落回不得盖掉）", g_m[30 * pg]);
      CK(nvn_dirty_lw_arm(g_m + 30 * pg, 2 * pg, 81) == 1, "⑧ 再武装"); s0 = g_served; t_backend = 1; g_prep(g_m + 30 * pg, 4); t_backend = 0; ms(30); CK(!nvn_dirty_lw_armed(81) && g_served == s0, "⑧ 直连层自己写前：只解除、不落"); }
    // ⑨ 映射 / 权限被改掉：段内的保护不碰（游戏设成不可访问的仍不可访问），段外恢复可读；游戏改过权限的段不武装
    { CK(nvn_dirty_lw_arm(g_m + 40 * pg, 4 * pg, 90) == 1, "⑨ 武装"); mprotect(g_m + 41 * pg, pg, PROT_NONE); nvn_dirty_lw_forget(g_m + 41 * pg, pg); CK(!nvn_dirty_lw_armed(90) && g_m[40 * pg] == 0x11 && g_m[43 * pg] == 0x11, "⑨ 段外恢复可读");
      int fd[2]; CK(!pipe(fd), "⑨ 管道"); errno = 0; CK(write(fd[1], g_m + 41 * pg, 1) < 0 && errno == EFAULT, "⑨ 段内仍不可访问"); CK(nvn_dirty_lw_arm(g_m + 40 * pg, 4 * pg, 91) == 0, "⑨ 含不可访问页：拒绝武装"); mprotect(g_m + 41 * pg, pg, PROT_READ | PROT_WRITE); close(fd[0]); close(fd[1]); }
    // ⑩ 游戏写（只写 1 字节）：先落完，其余字节是 GPU 的内容
    { arm(0, 100, 50 * pg, pg, 0x5A); CK(nvn_dirty_lw_arm(g_m + 50 * pg, pg, 100) == 1, "⑩ 武装"); g_m[50 * pg + 1] = 7; CK(g_m[50 * pg] == 0x5A && g_m[50 * pg + 1] == 7 && g_last_ev == NVN_LW_EV_WRITE, "⑩ 写一个字节：旁边 %#x（期望 0x5a）", g_m[50 * pg]); }
    // ⑫ 写陷阱（GPW-PAGE）：读不拦、照读游戏内存现有字节、不落；写 1 字节先落完整段再放行——其余字节是 GPU 的内容，写的那个字节是游戏的
    { arm(0, 120, 54 * pg, 2 * pg, 0x6B); CK(nvn_dirty_lw_arm_wo(g_m + 54 * pg, 2 * pg, 120) == 1, "⑫ 武装写陷阱"); int s0 = g_served; uint64_t w0 = st(NVN_LW_WO_WAIT);
      volatile uint8_t v = g_m[54 * pg + 3]; ms(40); CK(v == 0x11 && g_served == s0 && nvn_dirty_lw_armed(120), "⑫ 读不拦：读到 %#x（期望 0x11）、落 %d 次（期望 0）、仍武装", v, g_served - s0);
      uint64_t t0 = now_us(); g_m[55 * pg + 7] = 9; uint64_t us = now_us() - t0;
      CK(g_m[55 * pg + 7] == 9 && g_m[55 * pg] == 0x6B && g_m[54 * pg] == 0x6B && g_m[55 * pg + 8] == 0x6B, "⑫ 写一个字节：该字节 %#x（期望 9）、同页旁边 %#x 与另一页 %#x（期望 0x6b）", g_m[55 * pg + 7], g_m[55 * pg], g_m[54 * pg]);
      CK(g_served == s0 + 1 && g_last_ev == NVN_LW_EV_WRITE && !nvn_dirty_lw_armed(120), "⑫ 落 1 次、来由 = 写（得 %d 次、%d）、已解除", g_served - s0, g_last_ev);
      uint64_t h[NVN_LW_WO_HN], hs = 0; nvn_dirty_lw_wo_hist(h); for (int i = 0; i < NVN_LW_WO_HN; i++) hs += h[i];
      // 记的那一桶要和真等的时长对得上：真等的时长在 [落回线程睡的 20 毫秒, 本线程量到的 us] 里（上界随负载，所以不写死第 14 桶）
      int b = -1; for (int i = 0; i < NVN_LW_WO_HN; i++) if (h[i]) b = i;
      const uint64_t blo = b > 0 ? 1ull << b : 0, bhi = b >= 0 ? 2ull << b : 0;
      CK(st(NVN_LW_WO_WAIT) == w0 + 1 && hs == 1 && b >= 0 && blo <= us && bhi > 20000, "⑫ 写陷阱等待记 1 次、桶 [%llu, %llu) 微秒与真等的 [20000, %llu] 有交：次数 %llu、桶和 %llu",
         (unsigned long long)blo, (unsigned long long)bhi, (unsigned long long)us, (unsigned long long)(st(NVN_LW_WO_WAIT) - w0), (unsigned long long)hs);
      CK(nvn_dirty_lw_arm(g_m + 54 * pg, pg, 121) == 1 && nvn_dirty_lw_arm_wo(g_m + 54 * pg, 2 * pg, 122) == 0 && nvn_dirty_lw_armed(121), "⑫ 写陷阱不并掉里面的读陷阱（会把读放开）");
      nvn_dirty_lw_release(121); }
    // ⑬ 读 / 写陷阱各占一半槽、互不挤占（GPW-PAGE 真机局：读陷阱常驻 92 个时写陷阱一个都挂不上）：读陷阱挂满 96 个后第 97 个拒；写陷阱照样挂得上 96 个、第 97 个拒
    { const size_t n2 = 200 * pg; uint8_t *m2 = mmap(NULL, n2, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0); CK(m2 != MAP_FAILED, "⑬ 映射"); memset(m2, 0x22, n2); nvn_dirty_add_range(m2, n2);
      int r = 0, w = 0; for (int i = 0; i < 96; i++) r += nvn_dirty_lw_arm(m2 + (size_t)(2 * i) * pg, pg, 1000 + i);
      CK(r == 96 && nvn_dirty_lw_arm(m2 + 192 * pg, pg, 1196) == 0, "⑬ 读陷阱挂上 %d 个（期望 96）、第 97 个拒", r);
      for (int i = 0; i < 96; i++) w += nvn_dirty_lw_arm_wo(m2 + (size_t)(2 * i + 1) * pg, pg, 1100 + i);
      CK(w == 96 && nvn_dirty_lw_arm_wo(m2 + 194 * pg, pg, 1197) == 0, "⑬ 读陷阱占满后写陷阱挂上 %d 个（期望 96）、第 97 个拒", w);
      CK(st(NVN_LW_ARMED) == 192 && st(NVN_LW_WO_ARMED) == 96, "⑬ 在册 %llu（期望 192）、其中写陷阱 %llu（期望 96）", (unsigned long long)st(NVN_LW_ARMED), (unsigned long long)st(NVN_LW_WO_ARMED));
      nvn_dirty_remove_range(m2); CK(st(NVN_LW_ARMED) == 0 && st(NVN_LW_WO_ARMED) == 0, "⑬ 池注销：全解除（在册 %llu、写 %llu）", (unsigned long long)st(NVN_LW_ARMED), (unsigned long long)st(NVN_LW_WO_ARMED)); munmap(m2, n2); }
    // ⑪ 别名映射解除 2 秒后放掉、槽可再用；池注销时陷阱解除
    { ms(2100); nvn_dirty_lw_reap(); CK(nvn_dirty_lw_arm(g_m + 52 * pg, pg, 110) == 1 && st(NVN_LW_ARMED) == 1, "⑪ 再武装，在册 %llu（期望 1）", (unsigned long long)st(NVN_LW_ARMED)); nvn_dirty_remove_range(g_m); CK(g_m[52 * pg] == 0x11 && !nvn_dirty_lw_armed(110), "⑪ 池注销：陷阱解除"); }
    g_stop = 1; pthread_join(th, NULL);
    printf("%s t_dirty_landwatch：%d 条判据，%d 条不符\n", fails ? "✗" : "✓", checks, fails);
    return fails != 0;
}
void *hold_th(void *p) { nvn_dirty_lw_read_prep(p, 8); __atomic_store_n(&g_held, 1, __ATOMIC_RELEASE); while (__atomic_load_n(&g_held, __ATOMIC_ACQUIRE) != 2) ms(1); return NULL; }
void *rd2(void *p) { volatile uint8_t v = *(volatile uint8_t *)p; return (void *)(uintptr_t)v; }
