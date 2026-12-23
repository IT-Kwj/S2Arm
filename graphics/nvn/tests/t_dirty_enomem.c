// 写跟踪「段数上限安全阀」单测：有别名的池缺页解保护回 ENOMEM（内核不合并相邻段，段数到上限后切不出新段；
//   这种池不能走独占池的整段重试）时不崩，改为整串解除相连的只读页、整串记脏、这个池停跟踪、全部查询转保守。
// 反例来源（真机）：一款 UE4 游戏进标题前 mprotect(256 KB, 读写) 回 ENOMEM，页没恢复可写，下一次写 SIGSEGV 后 abort。
// 用 mprotect 钩子在解保护时注入 ENOMEM；钩子放行的调用照常下发真的 mprotect，写入能否完成由真实缺页验证。
#include "../gfx/nvn/nvn_dirty.h"
#include "s2a_t_result.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
// nvn_dirty.c 的读时等问「这个 pc 是不是游戏代码」：宿主单测没有原生层，这里一律当宿主代码
struct module; struct module *module_of(const void *p) { (void)p; return 0; }

static int (*g_hook)(void *, int, void *);
static void (*g_prep)(void *, size_t);
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc)) { g_hook = fn; }
void dm_guest_write_prep_register(void (*fn)(void *addr, size_t len)) { g_prep = fn; }
void dm_log(const char *fmt, ...) { (void)fmt; }
static volatile sig_atomic_t g_unhandled;
static void on_sig(int s, siginfo_t *si, void *uc) {
    if (g_hook && g_hook(si->si_addr, 1, uc)) return;
    // 没处理的缺页：生产上这里是 SIGSEGV → abort。单测记下来并把页改回可写让写入完成，好继续核对后面的项
    g_unhandled++;
    uintptr_t pg = (uintptr_t)si->si_addr & ~((uintptr_t)getpagesize() - 1);
    if (mprotect((void *)pg, (size_t)getpagesize(), PROT_READ | PROT_WRITE)) { signal(s, SIG_DFL); }
}

// 映射起点对齐到 64 页：保护块按绝对地址网格对齐，测试里的「块 0 / 块 1」要和映射起点同一网格（mmap 只保证页对齐）
static void *gmap(size_t n) {
    const size_t al = 64 * (size_t)getpagesize();
    uint8_t *p = mmap(NULL, n + al, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    return (void *)(((uintptr_t)p + al - 1) & ~(uintptr_t)(al - 1));
}
extern int (*nvn_dirty_mp_hook)(void *addr, size_t len, int prot);
static int fails, checks;
#define CK(c, ...) do { checks++; if (!(c)) { fails++; printf("✗ "); printf(__VA_ARGS__); printf("\n"); } else { printf("✓ "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static volatile int enomem_left;                       // 还要让几次「解保护（读写）」回 ENOMEM
static volatile uintptr_t rw_ok_a, rw_ok_e; static volatile int rw_ok_n, prot_calls;
static int hook(void *addr, size_t len, int prot) {
    if (prot & PROT_WRITE) {
        if (enomem_left > 0) { enomem_left--; errno = ENOMEM; return -1; }
        rw_ok_a = (uintptr_t)addr; rw_ok_e = (uintptr_t)addr + len; rw_ok_n++;
    } else prot_calls++;
    return 0;
}

int main(void) {
    struct sigaction sa = {0}; sa.sa_sigaction = on_sig; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
    nvn_dirty_mp_hook = hook;
    const size_t pg = (size_t)getpagesize();
    nvn_dirty_set_chunk_pages(4);   // 测试用小块

    // 有别名的池（另一个池盖着它的页 40）：不能整段重试，原先撞 ENOMEM 直接「没处理」→ 崩
    uint8_t *m = gmap(64 * pg);
    nvn_dirty_add_range(m, 64 * pg); nvn_dirty_add_range(m + 40 * pg, pg);
    nvn_dirty_protect(m, 16 * pg);              // 页 0..15：连续 4 块并成一次保护 → 一整串只读
    nvn_dirty_protect(m + 32 * pg, 4 * pg);     // 页 32..35：另一串，中间 16..31 可写
    const uint64_t stamp = nvn_dirty_now();
    CK(!nvn_dirty_tracking_unreliable(), "起点：跟踪可靠");

    // ① 写串中间（页 5，块 4..7）：块解保护回 ENOMEM → 安全阀整串解除 0..15
    enomem_left = 1; rw_ok_n = 0;
    m[5 * pg] = 1;
    CK(g_unhandled == 0, "写入不再是没处理的缺页（生产上就是 SIGSEGV → abort）：没处理 %d 次", (int)g_unhandled);
    CK(m[5 * pg] == 1, "写入落地");
    CK(rw_ok_n == 1 && rw_ok_a == (uintptr_t)m && rw_ok_e == (uintptr_t)(m + 16 * pg),
       "安全阀下发一次读写、正好是整串 [页 0, 页 16)：实际 %d 次 [页 %ld, 页 %ld)", rw_ok_n,
       (long)((rw_ok_a - (uintptr_t)m) / pg), (long)((rw_ok_e - (uintptr_t)m) / pg));
    CK(nvn_dirty_valve_count() == 1, "安全阀计数 1：实际 %llu", (unsigned long long)nvn_dirty_valve_count());
    // ② 整串记脏、全部查询转保守（别名池的页状态还是只读，查不准）
    CK(nvn_dirty_tracking_unreliable(), "置全局「跟踪不可靠」");
    CK(nvn_dirty_since(m, pg, stamp) == 1 && nvn_dirty_since(m + 15 * pg, pg, stamp) == 1, "串头 / 串尾页记脏");
    uint64_t gens[4];
    CK(nvn_dirty_page_gens(NULL, m + 40 * pg, pg, gens, 4) == -1, "逐页代际 -1（保守）");
    // ③ 整串已可写：再写页 0、15 不再缺页
    rw_ok_n = 0; m[0] = 2; m[15 * pg] = 2;
    CK(rw_ok_n == 0 && g_unhandled == 0, "整串可写：再写串头 / 串尾没有新的解保护（%d 次）", rw_ok_n);
    // ④ 停跟踪后不再加保护（不再往上切段）
    int pc = prot_calls; nvn_dirty_protect(m + 48 * pg, 4 * pg);
    CK(prot_calls == pc, "停跟踪的池不再下发只读保护");
    // ⑤ 另一串（32..35）还是只读：写它照常解块，不触发第二次安全阀
    rw_ok_n = 0; m[33 * pg] = 3;
    CK(rw_ok_n == 1 && nvn_dirty_valve_count() == 1 && g_unhandled == 0, "另一串照常按块解保护，没有第二次安全阀：解保护 %d 次、安全阀 %llu、没处理 %d",
       rw_ok_n, (unsigned long long)nvn_dirty_valve_count(), (int)g_unhandled);
    // ⑥ 负对照：安全阀自己也回 ENOMEM → 照旧不声称已处理（不能谎报，否则写入会无限重执行）
    uint8_t *z = gmap(16 * pg);
    nvn_dirty_add_range(z, 16 * pg); nvn_dirty_add_range(z + 12 * pg, pg); nvn_dirty_protect(z, 8 * pg);
    enomem_left = 2;
    CK(g_hook(z + 2 * pg, 1, NULL) == 0, "安全阀也失败：缺页回调返回「没处理」");
    CK(nvn_dirty_valve_count() == 1, "安全阀失败不计数");
    enomem_left = 0;
    printf("%s %d/%d dirty-enomem checks\n", fails ? "FAIL" : "PASS", checks - fails, checks);
    return S2A_T_RESULT("t_dirty_enomem", fails);
}
