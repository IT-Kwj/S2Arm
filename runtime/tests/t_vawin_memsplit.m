// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 进程实占按类拆（s2a_mem_split，D-MN9Q 12-18）：真实 Mach 查询，不起游戏、不占窗口（S2A_VAWIN_NORESERVE=1）。期望值按本测试自己分配的字节算：
//   mmap 64 MB 匿名（不是 malloc 的标签）并写满 → 「其他匿名」与实占各至少涨 60 MB；malloc 64 MB 并写满 → 「宿主 malloc」至少涨 60 MB；
//   共享存储的 Metal 缓冲 64 MB 写满 → 「图形映射」至少涨 60 MB、「其他匿名」不涨（它的页已在图形实占里，再加一遍就重复）；
//   各类合计 + 其余 = 实占（恒等）。负对照：旧 vawin.c 没有 s2a_mem_split，链接不过 = 红
#include "../src/native.h"
#include "s2a_t_result.h"
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#import <Metal/Metal.h>
static void *volatile g_sink;   // 交出去：malloc 的内存不逃逸时编译器可以把 memset 挪到量完之后
static int sum_ok(const s2a_mem_split_t *m) { return (int64_t)m->foot == (int64_t)(m->gfx + m->win_anon + m->win_file + m->malloc_b + m->other_anon) + m->rest; }
int main(void) {
    int bad = 0; s2a_mem_split_t a, b, c; const uint64_t n = 64ull << 20, want = 60ull << 20;
    s2a_mem_split(&a);
    if (!a.foot || !sum_ok(&a)) { printf("✗ 起点：实占 %llu、恒等式 %s\n", (unsigned long long)a.foot, sum_ok(&a) ? "成立" : "不成立"); bad++; }
    uint8_t *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, VM_MAKE_TAG(VM_MEMORY_APPLICATION_SPECIFIC_1), 0);
    if (p == MAP_FAILED) { puts("✗ mmap 失败"); return 1; }
    memset(p, 0x5a, n); g_sink = p; s2a_mem_split(&b);
    printf("匿名 64 MB：其他匿名 %llu → %llu MB，实占 %llu → %llu MB\n", (unsigned long long)(a.other_anon >> 20), (unsigned long long)(b.other_anon >> 20), (unsigned long long)(a.foot >> 20), (unsigned long long)(b.foot >> 20));
    if (b.other_anon < a.other_anon + want || b.foot < a.foot + want || !sum_ok(&b)) { puts("✗ 匿名 64 MB 没记进「其他匿名」或实占"); bad++; }
    uint8_t *q = malloc(n); if (!q) return 1; memset(q, 0x3c, n); g_sink = q; s2a_mem_split(&c);
    printf("malloc 64 MB：宿主 malloc %llu → %llu MB，其他匿名 %llu → %llu MB，窗口匿名 %llu → %llu MB，窗口文件 %llu → %llu MB，其余 %lld → %lld MB\n",
           (unsigned long long)(b.malloc_b >> 20), (unsigned long long)(c.malloc_b >> 20), (unsigned long long)(b.other_anon >> 20), (unsigned long long)(c.other_anon >> 20),
           (unsigned long long)(b.win_anon >> 20), (unsigned long long)(c.win_anon >> 20), (unsigned long long)(b.win_file >> 20), (unsigned long long)(c.win_file >> 20), (long long)(b.rest >> 20), (long long)(c.rest >> 20));
    if (c.malloc_b < b.malloc_b + want || !sum_ok(&c)) { puts("✗ malloc 64 MB 没记进「宿主 malloc」"); bad++; }
    if (c.other_anon > b.other_anon + (8ull << 20)) { puts("✗ malloc 的内存记成了「其他匿名」"); bad++; }
    {   // 共享存储的 Metal 缓冲：真设备，写满它的内容
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice(); s2a_mem_split_t d0, d1;
        if (!dev) { puts("✗ 没有 Metal 设备"); bad++; }
        else {
            s2a_mem_split(&d0);
            id<MTLBuffer> mb = [dev newBufferWithLength:n options:MTLResourceStorageModeShared]; memset(mb.contents, 0x77, n); g_sink = (__bridge void *)mb;
            s2a_mem_split(&d1);
            printf("Metal 共享缓冲 64 MB：图形映射 %llu → %llu MB，其他匿名 %llu → %llu MB，图形 %llu → %llu MB\n", (unsigned long long)(d0.gfx_mapped >> 20), (unsigned long long)(d1.gfx_mapped >> 20),
                   (unsigned long long)(d0.other_anon >> 20), (unsigned long long)(d1.other_anon >> 20), (unsigned long long)(d0.gfx >> 20), (unsigned long long)(d1.gfx >> 20));
            if (d1.gfx_mapped < d0.gfx_mapped + want) { puts("✗ Metal 共享缓冲没记进「图形映射」"); bad++; }
            if (d1.other_anon > d0.other_anon + (8ull << 20)) { puts("✗ Metal 共享缓冲记成了「其他匿名」（与图形实占重复）"); bad++; }
            if (!sum_ok(&d1)) { puts("✗ 恒等式不成立"); bad++; }
            [mb setPurgeableState:MTLPurgeableStateEmpty]; mb = nil;
        }
    }
    volatile uint8_t keep = p[n - 1] ^ q[n - 1]; (void)keep;
    return S2A_T_RESULT("t_vawin_memsplit", bad);
}
