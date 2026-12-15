// 即时存档映射对账（runtime/src/snapregions.h，D-CC27）：bash -c 'make native-test-snap_regions'
// 假窗口：保留 8 页、全不可访问（同宿主地址窗口的保留块），再按「存档那一刻」打开第 2–3 页读写、第 5 页只读。期望按这个布局手写：
//   ① 扫描得 2 块：[2, 4) rw-、[5, 6) r--（第 2、3 页两次 mprotect 分成两个映射项，同权限要并成一块）
//   ② 原样对账：0 段不可读（对照）
//   ③ 模拟恢复漏开：第 2–3 页设回不可访问 → 1 段 [2, 4)、2 页、快照时 rw- 现在 ---；第 5 页照旧可读，不算
//   ④ 查地址：第 3 页中间 → [2, 4) 那块；第 1 页、第 4 页 → 不在表里
//   ⑤ 恢复漏开后读那一页会被信号杀（负对照：说明 ③ 报的就是 D-CC27 那种会崩的块）
#include "../src/snapregions.h"
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
static void ck(const char *what, int ok) { printf("%s %s\n", ok ? "通" : "不通", what); bad |= !ok; }

int main(void) {
    const uint64_t pg = (uint64_t)getpagesize();
    uint8_t *w = mmap(NULL, 8 * pg, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (w == MAP_FAILED) { printf("不通 保留假窗口\n"); return 1; }
    const uint64_t b = (uint64_t)(uintptr_t)w;
    mprotect(w + 2 * pg, pg, PROT_READ | PROT_WRITE); mprotect(w + 3 * pg, pg, PROT_READ | PROT_WRITE);
    mprotect(w + 5 * pg, pg, PROT_READ);

    snap_region *t = NULL; int n = snap_regions_scan(b, 8 * pg, &t);
    printf("  扫描 %d 块：", n); for (int i = 0; i < n && i < 4; i++) { char p[4]; snap_prot_str(t[i].prot, p); printf(" [%llu, %llu) %s", (unsigned long long)((t[i].lo - b) / pg), (unsigned long long)((t[i].hi - b) / pg), p); } printf("\n");
    ck("① 扫描得 [2, 4) rw- 与 [5, 6) r-- 两块", n == 2 && t[0].lo == b + 2 * pg && t[0].hi == b + 4 * pg && t[0].prot == (VM_PROT_READ | VM_PROT_WRITE)
        && t[1].lo == b + 5 * pg && t[1].hi == b + 6 * pg && t[1].prot == VM_PROT_READ);

    snap_region m[4]; uint64_t bytes = 0; int k = snap_regions_diff(t, n, m, 4, &bytes);
    ck("② 原样对账 0 段不可读（对照）", k == 0 && bytes == 0);

    mprotect(w + 2 * pg, 2 * pg, PROT_NONE);
    k = snap_regions_diff(t, n, m, 4, &bytes);
    printf("  恢复漏开后对账 %d 段 %llu 页\n", k, (unsigned long long)(bytes / pg));
    ck("③ 漏开的 [2, 4) 报 1 段 2 页、快照时 rw- 现在 ---", k == 1 && bytes == 2 * pg && m[0].lo == b + 2 * pg && m[0].hi == b + 4 * pg
        && m[0].prot == (VM_PROT_READ | VM_PROT_WRITE) && m[0].max == 0);

    const snap_region *f = snap_regions_find(t, n, b + 3 * pg + 5);
    ck("④ 第 3 页中间在 [2, 4) 那块；第 1、4 页不在表里", f == &t[0] && !snap_regions_find(t, n, b + pg) && !snap_regions_find(t, n, b + 4 * pg));

    pid_t c = fork();
    if (c == 0) { volatile uint8_t v = w[2 * pg]; (void)v; _exit(0); }
    int st = 0; waitpid(c, &st, 0);
    ck("⑤ 读漏开的那一页被信号杀（负对照）", WIFSIGNALED(st));

    free(t); munmap(w, 8 * pg);
    printf(bad ? "🔴 t_snap_regions 有不通\n" : "✓ t_snap_regions 全通\n");
    return bad;
}
