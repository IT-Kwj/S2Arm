// 安卓 / 鸿蒙地址窗口保留（vawin_android.inc）：先按 75 GiB 保留、保留不到退回 72 GiB、两次都不到不持有。
// 期望按 runtime/include/s2a_window.h 的说明手写（75 / 72 GiB、1 GiB 对齐、整块在 2^39 以下），不读被测常量推算。
// 用法：android/tests/win_reserve_test.sh；保留由本文件的 plat_vm_reserve 桩做（环境变量 S2A_T_REFUSE_GIB 点名拒哪个大小）。
#define S2A_UNIT_TEST 1
#define S2A_LOGCAP_IMPL 1   // 日志出口由本文件给（s2a_log_out），收进 g_log 供核对
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../native/runtime/platform/vawin_android.inc"

#define GIB (1ull << 30)
static char g_log[4096];
static uint64_t g_calls[4][3];
static int g_ncalls;

void s2a_log_out(int fd, const char *p, size_t n) {
    (void)fd; size_t have = strlen(g_log);
    if (have + n < sizeof g_log) { memcpy(g_log + have, p, n); g_log[have + n] = 0; }
}
size_t plat_page_size(void) { return (size_t)sysconf(_SC_PAGESIZE); }

// 桩：S2A_T_REFUSE_GIB 里点到的大小（逗号分隔的 GiB 数）回 ENOMEM；其余真保留 PROT_NONE，按 alignment 对齐、不越过 limit。
int plat_vm_reserve(size_t size, size_t alignment, uint64_t limit, void **out) {
    if (g_ncalls < 4) { g_calls[g_ncalls][0] = size; g_calls[g_ncalls][1] = alignment; g_calls[g_ncalls][2] = limit; }
    g_ncalls++;
    const char *refuse = getenv("S2A_T_REFUSE_GIB");
    for (const char *p = refuse; p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : "")
        if ((uint64_t)strtoull(p, NULL, 10) * GIB == size) return ENOMEM;
    for (uint64_t hint = 64 * GIB; hint + size <= limit; hint += 64 * GIB) {
        void *m = mmap((void *)(uintptr_t)hint, size + alignment, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (m == MAP_FAILED) continue;
        uint64_t lo = (uint64_t)(uintptr_t)m, a = (lo + alignment - 1) & ~((uint64_t)alignment - 1);
        if (a + size > limit) { munmap(m, size + alignment); continue; }
        if (a > lo) munmap(m, a - lo);
        if (lo + size + alignment > a + size) munmap((void *)(uintptr_t)(a + size), lo + size + alignment - a - size);
        *out = (void *)(uintptr_t)a; return 0;
    }
    return ENOMEM;
}

static int bad;
#define CHECK(c, what) do { if (c) printf("  ok %s\n", what); else { printf("  ✗ %s\n", what); bad++; } } while (0)

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    uint64_t b = 0, n = 0;
    s2a_window_get(&b, &n);
    if (!strcmp(mode, "full")) {
        CHECK(g_ncalls == 1 && g_calls[0][0] == 75 * GIB, "① 先按 75 GiB 保留，一次就成");
        CHECK(g_calls[0][1] == GIB && g_calls[0][2] == 1ull << 39, "① 要求 1 GiB 对齐、上限 2^39");
        CHECK(s2a_window_ok() && n == 75 * GIB && b && !(b & (GIB - 1)) && b + n <= 1ull << 39, "① 持有 75 GiB，1 GiB 对齐，整块在 2^39 以下");
        uint64_t h0, l0, h1, l1;
        s2a_low_holes(&h0, &l0);
        s2a_window_trim(72 * GIB);
        s2a_low_holes(&h1, &l1);
        s2a_window_get(&b, &n);
        CHECK(n == 72 * GIB && h1 - h0 == 3 * GIB, "① 收到 72 GiB 后，还回的 3 GiB 尾部算进空洞（按实际保留的 75 GiB 算尾）");
    } else if (!strcmp(mode, "fallback")) {
        CHECK(g_ncalls == 2 && g_calls[0][0] == 75 * GIB && g_calls[1][0] == 72 * GIB, "② 75 GiB 保留不到，再按 72 GiB 保留");
        CHECK(s2a_window_ok() && n == 72 * GIB && !(b & (GIB - 1)) && b + n <= 1ull << 39, "② 持有 72 GiB 退路窗口，整块在 2^39 以下");
        CHECK(strstr(g_log, "75 GiB 保留失败") && strstr(g_log, "退回 72 GiB"), "② 日志写明 75 GiB 失败、退回 72 GiB");
        uint64_t h0, l0, h1, l1;
        s2a_low_holes(&h0, &l0);
        s2a_window_trim(71 * GIB);
        s2a_low_holes(&h1, &l1);
        CHECK(h1 - h0 == GIB, "② 退路窗口收 1 GiB：尾部按实际保留的 72 GiB 算，不多算 3 GiB");
    } else if (!strcmp(mode, "none")) {
        CHECK(g_ncalls == 2 && !s2a_window_ok() && b == 0 && n == 0, "③ 75 / 72 GiB 都保留不到：不持有窗口");
        CHECK(strstr(g_log, "72 GiB 保留失败") && strstr(g_log, "不再回退"), "③ 日志写明不再回退");
    } else { printf("用法：%s full|fallback|none\n", argv[0]); return 2; }
    if (bad) printf("保留调用 %d 次；日志：\n%s", g_ncalls, g_log);
    printf("%s：%d 项不过\n", mode, bad);
    return bad ? 1 : 0;
}
