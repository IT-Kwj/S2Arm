// 写跟踪「切点落在固定网格上」单测：保护块按绝对地址对齐后，池内部的切点只可能是网格点，
//   池在同一段内存里反复生灭（起点不同 / 起点相同）都不再累积新切点；分块 0（逐页，苹果路径）行为不变。
// 反例来源（真机）：内核不合并相邻段，加 / 解保护切出的段永久留着；块按池起点对齐时，内存再登记成起点不同的池，
//   内部切点整批换位置，段数随运行时长涨到上限，解保护回 ENOMEM 后崩溃（一款 UE4 游戏进标题前）。
// 「切点」= 本模块下发过的每次 mprotect 区间的两端（钩子记录，照常下发真的 mprotect；写入走真实缺页）。
#include "../gfx/nvn/nvn_dirty.h"
#include "s2a_t_result.h"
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
static void on_sig(int s, siginfo_t *si, void *uc) { if (g_hook && g_hook(si->si_addr, 1, uc)) return; signal(s, SIG_DFL); }
extern int (*nvn_dirty_mp_hook)(void *addr, size_t len, int prot);

static int fails, checks;
#define CK(c, ...) do { checks++; if (!(c)) { fails++; printf("✗ "); } else printf("✓ "); printf(__VA_ARGS__); printf("\n"); } while (0)

enum { MAXCUT = 8192 };
static volatile uintptr_t cuts[MAXCUT]; static volatile int ncut, overflow;
static volatile uintptr_t last_a, last_e; static volatile int calls;
static void add_cut(uintptr_t a) {
    for (int i = 0; i < ncut; i++) if (cuts[i] == a) return;
    if (ncut < MAXCUT) cuts[ncut++] = a; else overflow = 1;
}
static int hook(void *addr, size_t len, int prot) {
    (void)prot; add_cut((uintptr_t)addr); add_cut((uintptr_t)addr + len);
    last_a = (uintptr_t)addr; last_e = (uintptr_t)addr + len; calls++;
    return 0;
}
static void *gmap(size_t n, size_t al) {
    uint8_t *p = mmap(NULL, n + al, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    return (void *)(((uintptr_t)p + al - 1) & ~(uintptr_t)(al - 1));
}
// 一个池的一生：登记、整池加保护、零散写几页（缺页按块解保护）、再加保护、销毁（恢复可写）
static void pool_life(uint8_t *base, size_t pages, size_t pg) {
    nvn_dirty_add_range(base, pages * pg);
    nvn_dirty_protect(base, pages * pg);
    for (size_t k = 1; k < pages; k += 7) base[k * pg] = (uint8_t)k;
    nvn_dirty_protect(base, pages * pg);
    for (size_t k = 3; k < pages; k += 11) base[k * pg + 1] = (uint8_t)k;
    nvn_dirty_remove_range(base);
}

int main(void) {
    struct sigaction sa = {0}; sa.sa_sigaction = on_sig; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
    nvn_dirty_mp_hook = hook;
    const size_t pg = (size_t)getpagesize(), CP = 4, grid = CP * pg;
    nvn_dirty_set_chunk_pages(CP);

    // ① 起点不同的池反复生灭：20 个池、起点依次后移 1 页、各 100 页，同一段 256 页的内存里
    uint8_t *M = gmap(256 * pg, 64 * pg);
    uintptr_t bases[40]; int nb = 0;
    for (int k = 0; k < 20; k++) { uint8_t *b = M + (size_t)k * pg; bases[nb++] = (uintptr_t)b; bases[nb++] = (uintptr_t)(b + 100 * pg); pool_life(b, 100, pg); }
    int off_grid = 0, at_edge = 0;
    for (int i = 0; i < ncut; i++) {
        if ((cuts[i] - (uintptr_t)M) % grid == 0) continue;
        int edge = 0; for (int j = 0; j < nb; j++) if (cuts[i] == bases[j]) edge = 1;
        if (edge) at_edge++; else off_grid++;
    }
    CK(!overflow, "切点记录没溢出（%d 个）", ncut);
    CK(off_grid == 0, "池内部切点全在网格上：不在网格也不是池边界的切点 %d 个（应为 0；落在池边界上的 %d 个）", off_grid, at_edge);
    const int bound = (int)((100 + 19) / CP + 2) + nb;   // 网格点（池覆盖的 [M, M+119 页] 内）+ 各池边界
    CK(ncut <= bound, "切点上界：%d ≤ 网格点 + 池边界 = %d", ncut, bound);

    // ② 起点相同的池反复生灭：第 1 轮之后不再出现新切点
    uint8_t *S = gmap(64 * pg, 64 * pg) ; S += 2 * pg;   // 起点故意不在网格上
    pool_life(S, 50, pg);
    const int after1 = ncut;
    for (int k = 0; k < 10; k++) pool_life(S, 50, pg);
    CK(ncut == after1, "同一起点的池再生灭 10 轮不增切点：第 1 轮后 %d，10 轮后 %d", after1, ncut);

    // ③ 分块 0（逐页，苹果路径）：加保护正好下发所写的页，行为不变
    nvn_dirty_set_chunk_pages(0);
    uint8_t *A = gmap(16 * pg, 64 * pg) + pg;
    nvn_dirty_add_range(A, 16 * pg);
    calls = 0; nvn_dirty_protect(A + 3 * pg, 3 * pg);
    CK(calls == 1 && last_a == (uintptr_t)(A + 3 * pg) && last_e == (uintptr_t)(A + 6 * pg), "分块 0：保护正好是 [页 3, 页 6)（%d 次）", calls);
    calls = 0; A[4 * pg] = 1;
    CK(calls == 1 && last_a == (uintptr_t)(A + 4 * pg) && last_e == (uintptr_t)(A + 5 * pg), "分块 0：缺页正好解 [页 4, 页 5)（%d 次）", calls);
    nvn_dirty_remove_range(A);

    printf("%s %d/%d dirty-grid checks\n", fails ? "FAIL" : "PASS", checks - fails, checks);
    return S2A_T_RESULT("t_dirty_grid", fails);
}
