// 写跟踪「缺页换栈」单测：信号栈小的线程写到受保护页时，缺页处理不能在原信号栈上跑到撞保护页。
// 反例来源（真机，musl 平台）：宿主视频解码线程写受保护的游戏页，缺页处理跑在 musl 给每个线程装的 28 KB 信号栈上，
//   处理链（含 mprotect 进 libc）约 28.9 KB，撞信号栈底保护页，进程崩溃；三次逐字节同址。
// 这里用 mprotect 钩子在解保护时吃掉 48 KB 栈（代替真机上 libc 那段深调用），在子进程里让一个装了 32 KB 信号栈（底部带保护页）的
//   线程写受保护页：
//   - 编成 NVN_DIRTY_FAULT_STACK=1（改后）：写入完成、记脏、换栈计数 +1、换栈期间信号全屏蔽、钩子跑时 sp 不在原信号栈上；
//     信号栈 256 KB 的线程不换栈（计数不变）；同线程第二次缺页复用专用栈。
//   - 编成 NVN_DIRTY_FAULT_STACK=0（负对照 = 改前行为）：同一场景子进程被信号杀掉。
#include "../gfx/nvn/nvn_dirty.h"
#include "s2a_t_result.h"
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
// nvn_dirty.c 的读时等问「这个 pc 是不是游戏代码」：宿主单测没有原生层，这里一律当宿主代码
struct module; struct module *module_of(const void *p) { (void)p; return 0; }

#ifndef NVN_DIRTY_FAULT_STACK
#error "单测要显式编成 -DNVN_DIRTY_FAULT_STACK=1（改后）或 =0（负对照）"
#endif

static int (*g_hook)(void *, int, void *);
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc)) { g_hook = fn; }
void dm_guest_write_prep_register(void (*fn)(void *addr, size_t len)) { (void)fn; }
void dm_log(const char *fmt, ...) { (void)fmt; }
static void on_sig(int s, siginfo_t *si, void *uc) {
    (void)s;
    if (g_hook && g_hook(si->si_addr, 1, uc)) return;
    _exit(90);   // 没认领：生产上是崩溃
}

static int fails, checks;
#define CK(c, ...) do { checks++; if (!(c)) { fails++; printf("✗ "); printf(__VA_ARGS__); printf("\n"); } else { printf("✓ "); printf(__VA_ARGS__); printf("\n"); } } while (0)

extern int (*nvn_dirty_mp_hook)(void *addr, size_t len, int prot);
static volatile int g_deep;                       // 解保护时吃多少栈（0 = 不吃）
static volatile uintptr_t g_alt_lo, g_alt_hi;     // 当前线程原信号栈范围
static volatile int g_hook_on_alt, g_hook_unmasked, g_hook_calls;
__attribute__((noinline)) static void eat_stack(void) {
    volatile char buf[48 << 10];
    for (size_t i = sizeof buf; i > 0; i -= 512) buf[i - 1] = (char)i;   // 从高往低逐段碰，像真调用链一样往下长
    buf[0] = 1;
}
static int mp_hook(void *addr, size_t len, int prot) {
    (void)addr; (void)len;
    if (prot & PROT_WRITE) {
        g_hook_calls++;
        const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
        if (sp >= g_alt_lo && sp < g_alt_hi) g_hook_on_alt++;
        sigset_t cur; pthread_sigmask(SIG_BLOCK, NULL, &cur);
        if (!sigismember(&cur, SIGUSR1)) g_hook_unmasked++;
        if (g_deep) eat_stack();
    }
    return 0;   // 放行：照常下发真的 mprotect
}

typedef struct { size_t alt; volatile uint8_t *p; int writes; } job;
static void *writer(void *v) {
    job *j = v;
    const size_t pg = (size_t)getpagesize();
    uint8_t *m = mmap(NULL, j->alt + pg, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    mprotect(m, pg, PROT_NONE);   // 信号栈底的保护页（同 musl）
    stack_t ss = { .ss_sp = m + pg, .ss_size = j->alt, .ss_flags = 0 };
    if (sigaltstack(&ss, NULL)) { perror("sigaltstack"); _exit(91); }
    g_alt_lo = (uintptr_t)(m + pg); g_alt_hi = (uintptr_t)(m + pg + j->alt);
    for (int i = 0; i < j->writes; i++) { j->p[(size_t)i * pg] = (uint8_t)(7 + i); }
    stack_t off = { .ss_flags = SS_DISABLE }; sigaltstack(&off, NULL);
    return NULL;
}
static void run_writer(size_t alt, volatile uint8_t *p, int writes) {
    job j = { alt, p, writes }; pthread_t t;
    pthread_create(&t, NULL, writer, &j); pthread_join(t, NULL);
}

// 子进程里跑整个场景，退出码 = 失败条数
static int scenario(void) {
    struct sigaction sa = {0}; sa.sa_sigaction = on_sig; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
    nvn_dirty_mp_hook = mp_hook;
    const size_t pg = (size_t)getpagesize();
    uint8_t *m = mmap(NULL, 64 * pg, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    nvn_dirty_add_range(m, 64 * pg);

    // ① 小信号栈线程，解保护链吃 48 KB 栈：要能写完
    nvn_dirty_protect(m, pg); uint64_t stamp = nvn_dirty_now();
    g_deep = 1; g_hook_calls = 0;
    run_writer(32 << 10, m, 1);
    CK(m[0] == 7, "小信号栈线程写受保护页：写入完成（没崩）");
    CK(nvn_dirty_since(m, pg, stamp) == 1, "写过的页记脏");
    CK(nvn_dirty_fault_stack_switches() == 1, "换栈 1 次（实际 %llu）", (unsigned long long)nvn_dirty_fault_stack_switches());
    CK(g_hook_calls == 1 && g_hook_on_alt == 0, "解保护时 sp 不在原信号栈上（调用 %d 次，在原栈上 %d 次）", g_hook_calls, g_hook_on_alt);
    CK(g_hook_unmasked == 0, "换栈期间可屏蔽信号全屏蔽（SIGUSR1 未屏蔽 %d 次）", g_hook_unmasked);

    // ② 同一线程连续两次缺页（第二次复用本线程专用栈）
    nvn_dirty_protect(m + 2 * pg, 2 * pg);
    run_writer(32 << 10, m + 2 * pg, 2);
    CK(m[2 * pg] == 7 && m[3 * pg] == 8, "同线程第二次缺页也写完");
    CK(nvn_dirty_fault_stack_switches() == 3, "两次各换一次栈（累计 %llu）", (unsigned long long)nvn_dirty_fault_stack_switches());

    // ③ 信号栈 256 KB 的线程（游戏线程）：就地跑，不换栈
    nvn_dirty_protect(m + 8 * pg, pg);
    g_hook_on_alt = 0; g_hook_calls = 0;
    run_writer(256 << 10, m + 8 * pg, 1);
    CK(m[8 * pg] == 7, "大信号栈线程写完");
    CK(nvn_dirty_fault_stack_switches() == 3, "大信号栈线程不换栈（累计 %llu）", (unsigned long long)nvn_dirty_fault_stack_switches());
    CK(g_hook_calls == 1 && g_hook_on_alt == 1, "大信号栈线程的解保护就在原信号栈上跑");
    return fails;
}

int main(void) {
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) { int f = scenario(); fflush(stdout); _exit(f > 80 ? 80 : f); }
    // 等子进程最多 10 秒：撞保护页时 Linux 直接杀进程，macOS 上（处理中 SIGSEGV 被屏蔽）子进程会卡在缺页里空转，超时杀掉也算「没正常跑完」
    int st = 0, hung = 0;
    for (int i = 0; i < 1000 && waitpid(pid, &st, WNOHANG) == 0; i++) usleep(10000);
    if (waitpid(pid, &st, WNOHANG) == 0) { hung = 1; kill(pid, SIGKILL); waitpid(pid, &st, 0); }
#if NVN_DIRTY_FAULT_STACK
    CK(!hung && WIFEXITED(st) && WEXITSTATUS(st) == 0, "改后：子进程正常退出、场景全过（%s %d）",
       hung ? "卡死超时" : WIFEXITED(st) ? "退出码" : "被信号杀", WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st));
    printf("%s %d/%d dirty-fault-stack checks\n", fails ? "FAIL" : "PASS", checks - fails, checks);
    return S2A_T_RESULT("t_dirty_fault_stack", fails);
#else
    CK(hung || WIFSIGNALED(st), "负对照（不换栈 = 改前）：小信号栈线程缺页处理撞保护页，子进程没能跑完（%s %d）",
       hung ? "卡死超时" : WIFSIGNALED(st) ? "被信号杀" : "退出码", hung ? 10 : WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
    printf("%s %d/%d dirty-fault-stack negative-control checks\n", fails ? "FAIL" : "PASS", checks - fails, checks);
    return S2A_T_RESULT("t_dirty_fault_stack_neg", fails);
#endif
}
