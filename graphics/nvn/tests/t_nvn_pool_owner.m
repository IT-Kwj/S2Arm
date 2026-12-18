// 遗留池登记（12-18）：公开 NVN 接口建池，看前端认不认得出三种遗留登记、该顶替的顶替。期望按 NVN 语义手写，不由被测实现推出：
//   ① 同一个池对象没 Finalize 又 Initialize（换到另一段存储）：新池顶替旧池，记一条遗留；旧那段之后再建同起点的池，不再算「同起点两个活池」
//   ② 游戏拷了一份池对象（魔数是 POOL、对象不是我们建的）再拿它 Initialize：记一条遗留，但不注销任何东西（那份字段是别的池的）——原池照样活着
//   ③ 两个活池同起点：记一条遗留
//   ④ 新池被一个活池整段盖住、那个池的内存已有页不在映射里（游戏释放了它却没 Finalize）：记一条遗留；被整段映射着的池盖住（合法的套池）不记
//   改前：没有活池表，①②③④ 一条都不记，① 的旧登记一直挂着
#include "nvn_protos.h"
#import <Foundation/Foundation.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

extern void *h_nvnBootstrapLoader(const char *name);
uint64_t nvn_pool_stale_n(void);   // hle_nvn.c：遗留池条数
int nvn_dirty_tracked(const void *addr, size_t len);   // nvn_dirty.c：这一段有没有登记着的脏页跟踪区间
// 游戏映射表的替身（hle_nvn.c 按它判游戏还没还掉池的内存）：g_map 那段映射着、g_freed 那段游戏已还掉，其余算没映射
extern int (*nvn_pool_mapped_fn)(uint64_t addr, uint64_t size);
static uintptr_t g_map_lo, g_map_hi, g_freed_lo, g_freed_hi;
static int fake_mapped(uint64_t a, uint64_t n) { return a >= g_map_lo && a + n <= g_map_hi && !(a < g_freed_hi && g_freed_lo < a + n); }
static NVNdevice device;
static unsigned checks;
static const char *phase = "初始化";
enum { SZ = 0x10000 };
#define REQUIRE(x) do { checks++; if (!(x)) { printf("✗ t_nvn_pool_owner：[%s] %s:%d: %s\n", phase, __FILE__, __LINE__, #x); exit(1); } } while (0)
static void *load(const char *name) { void *entry = h_nvnBootstrapLoader(name); REQUIRE(entry != NULL); return entry; }
#define API(name) ((NVNT_##name)load(#name))
static void init(NVNmemoryPool *p, void *mem, size_t size) {
    NVNmemoryPoolBuilder pb; API(nvnMemoryPoolBuilderSetDefaults)(&pb); API(nvnMemoryPoolBuilderSetDevice)(&pb, &device);
    API(nvnMemoryPoolBuilderSetStorage)(&pb, mem, size);
    API(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    REQUIRE(API(nvnMemoryPoolInitialize)(p, &pb));
}
static uint8_t *region(size_t n) { void *m = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); REQUIRE(m != MAP_FAILED); memset(m, 0, n); return m; }
int main(void) {
    @autoreleasepool {
        NVNdeviceBuilder db; API(nvnDeviceBuilderSetDefaults)(&db); REQUIRE(API(nvnDeviceInitialize)(&device, &db));
        uint8_t *a = region(SZ), *b = region(SZ), *c = region(SZ);
        uint64_t n0 = nvn_pool_stale_n();

        phase = "① 同一对象没 Finalize 又 Initialize";
        NVNmemoryPool p, q; memset(&p, 0, sizeof p);
        init(&p, a, SZ); REQUIRE(nvn_pool_stale_n() == n0);
        init(&p, b, SZ); REQUIRE(nvn_pool_stale_n() == n0 + 1);
        init(&q, a, SZ); REQUIRE(nvn_pool_stale_n() == n0 + 1);   // p 在 a 上的旧登记已顶替掉：a 上只有 q 一个活池

        phase = "② 拷一份池对象再 Initialize";
        NVNmemoryPool p2; memcpy(&p2, &p, sizeof p2);
        init(&p2, c, SZ); REQUIRE(nvn_pool_stale_n() == n0 + 2);
        phase = "③ 同起点两个活池（p 没被 p2 注销，还在 b 上）";
        NVNmemoryPool s; init(&s, b, SZ); REQUIRE(nvn_pool_stale_n() == n0 + 3);

        phase = "④ 合法套池：外层整段映射着";
        uint8_t *u = region(4 * SZ); NVNmemoryPool up, vp; nvn_pool_mapped_fn = fake_mapped; g_map_lo = (uintptr_t)u; g_map_hi = g_map_lo + 4 * SZ;
        init(&up, u, 4 * SZ); init(&vp, u + SZ, SZ); REQUIRE(nvn_pool_stale_n() == n0 + 3);
        phase = "④ 外层的内存已还掉一页，没 Finalize";
        uint8_t *w = region(4 * SZ); NVNmemoryPool wp, yp;
        g_map_lo = (uintptr_t)w; g_map_hi = g_map_lo + 4 * SZ;
        init(&wp, w, 4 * SZ);
        g_freed_lo = (uintptr_t)w + 3 * SZ; g_freed_hi = g_freed_lo + SZ;   // 游戏还掉了 wp 的最后一段，没 Finalize
        init(&yp, w + SZ, SZ); REQUIRE(nvn_pool_stale_n() == n0 + 4);

        phase = "⑤ 同起点一短一长两个活池，注销长的：脏页跟踪只撤长的那条";
        nvn_pool_mapped_fn = NULL;
        uint8_t *x = region(2 * SZ); NVNmemoryPool xs, xl;
        init(&xs, x, SZ); init(&xl, x, 2 * SZ);   // 短的先登记：按起点找会先找到短的那条
        REQUIRE(nvn_dirty_tracked(x + SZ + 0x100, 16));
        API(nvnMemoryPoolFinalize)(&xl);
        REQUIRE(!nvn_dirty_tracked(x + SZ + 0x100, 16));   // 长池独有的那段不再跟踪
        REQUIRE(nvn_dirty_tracked(x + 0x100, 16));           // 短池还活着，它的区间还在
        API(nvnMemoryPoolFinalize)(&xs);
        REQUIRE(!nvn_dirty_tracked(x + 0x100, 16));

        NVNmemoryPool *all[] = {&p, &q, &p2, &s, &up, &vp, &wp, &yp};
        for (size_t i = 0; i < sizeof all / sizeof *all; i++) API(nvnMemoryPoolFinalize)(all[i]);
        printf("✓ t_nvn_pool_owner：全部通过（%u 项检查）\n", checks);
    }
    return 0;
}
