// t_msample：malloc 按调用点采样（msample.c，S2A_MALLOC_SAMPLE=1）——在用估值对 / 释放后归零 / realloc 按新大小 / 大块按跨格数加权 / 原地扩只算最后一版
//   期望值手算：每 64 KB 抽一次，4000 × 16 KB 留着 = 62.5 MB；同样 4000 × 16 KB 申请即释放 = 0；1 MB realloc 到 8 MB 留着 = 8 MB；
//   一块按 1024 × 368 B 一步扩 130 次（贴图登记表 nvn_be_reg_tex 的扩法，Darwin 大块几乎每次原地扩）留着 = 末版 130 × 1024 × 368 B = 46.76 MB，
//   按 64 KB 一格是 748 或 749 格 = 46.75 / 46.81 MB，打印 46.8；原地扩不减旧那份时累加历次大小（约 3 GB）
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
void s2a_msample_note(const char *when);
__attribute__((constructor(101))) static void on(void) { setenv("S2A_MALLOC_SAMPLE", "1", 1); }   // 先于 msample.c 的构造函数（200）
__attribute__((noinline)) static void *hot(size_t n) { void *p = malloc(n); __asm__ volatile("" ::: "memory"); return p; }
__attribute__((noinline)) static void *cold(size_t n) { void *p = malloc(n); __asm__ volatile("" ::: "memory"); return p; }
static int g_inplace;   // 原地扩的次数：0 = 这台机器没走到原地扩，用例没覆盖要测的情形，自己报红
__attribute__((noinline)) static void *grow(void) {
    void *p = NULL;
    for (int k = 1; k <= 130; k++) { void *q = realloc(p, (size_t)k * 1024 * 368); if (!q) return p; if (q == p) g_inplace++; p = q; }
    __asm__ volatile("" ::: "memory"); return p;
}
int main(void) {
    static void *keep[4000]; for (int i = 0; i < 4000; i++) keep[i] = hot(16384);
    for (int i = 0; i < 4000; i++) free(cold(16384));
    void *r = realloc(hot(1 << 20), 8 << 20);
    void *g = grow();
    char path[] = "/tmp/t_msample_XXXXXX"; int fd = mkstemp(path); fflush(stderr); int sv = dup(2); dup2(fd, 2);
    s2a_msample_note("单测"); fflush(stderr); dup2(sv, 2); close(sv);
    FILE *f = fopen(path, "r"); char line[2048], all[16384] = ""; while (f && fgets(line, sizeof line, f)) strncat(all, line, sizeof all - strlen(all) - 1); if (f) fclose(f); unlink(path);
    fputs(all, stdout);
    int bad = 0; const char *p = strstr(all, "估在用 ");
    double tot = p ? atof(p + strlen("估在用 ")) : -1;
    if (tot < 117.1 || tot > 117.5) { printf("✗ 估在用合计应 117.3 MB（62.5 留着 + 0 已释放 + 8 realloc + 46.8 原地扩），得 %.1f\n", tot); bad++; }
    if (!strstr(all, "估在用 62.5 MB")) { printf("✗ 留着的调用点应估 62.5 MB\n"); bad++; }
    if (!strstr(all, "估在用 8.0 MB（抽中 1 次，其中 ≥128 KB 1 次）")) { printf("✗ realloc 到 8 MB 应按新大小加权 8.0 MB\n"); bad++; }
    if (!g_inplace) { printf("✗ 130 次扩块一次都没原地扩：没覆盖要测的情形\n"); bad++; }
    if (!strstr(all, "估在用 46.8 MB")) { printf("✗ 原地扩 %d 次的那块应只算末版 46.8 MB（不累加历次大小）\n", g_inplace); bad++; }
    (void)keep; (void)r; (void)g;
    printf("%s t_msample：%d 处不符\n", bad ? "✗" : "✓", bad); return bad != 0;
}
