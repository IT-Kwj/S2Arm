// #2696：虚拟池里跨几段物理内存的缓冲绑定，GPU 写和读必须落在同一个 Metal 对象、同一份内存——游戏的物理页。生产 nvn_mtl.m 编进本 TU（取它的 gpu_addr_want：
//   存储 / 顶点 / 间接参数绑定解析走的就是这条），NVN 对象走公开接口（hle_nvn.c 的 MemoryPoolInitialize / MapVirtual / QueueSubmitCommands），GPU 读写用本单测自带的 Metal 计算核。
// 期望按 NVN 语义手写，不由被测实现推出：Switch 上虚拟池是 GPU 页表，虚拟偏移 v 处的字节就是映射挂上的物理页里的字节；GPU 往虚拟地址写，写进的是物理页，
//   之后从任何指向同一物理页的地址读（另一个虚拟地址、CPU 读物理池）都读到写的值。
// 现场（一款大型 3D 游戏的 Mac 局 h / i，12-17）：计算核往虚拟池 10 MB 的整段绑定写间接参数，这段跨 3 段不连续的 4 MB 物理池；宿主给整段建了匿名副本，写进副本；
//   间接绘制按参数地址首字节查，落在物理池的别名上，读到物理页里的旧值 → 地面和角色不画。
// 物理池每个 32 位字写「0xC0000000 | 字号」。虚拟池两段不连续的映射（宿主页 16 KB 对齐）：虚拟 [0, 0x8000) ← 物理 0x20000，虚拟 [0x8000, 0x10000) ← 物理 0x8000：
//   ① 整段绑定 [0, 0x10000)（首字节查、要整段）与单字读 0xC000（首字节查、要 4 字节）解析到同一个 Metal 对象，偏移差 = 0xC000（单字读在另一条线程、隔一次别的查找，同现场：写绑定与读参数在不同编码线程查）
//   ② 先查单字、再查整段（另一组映射：虚拟 [0x20000, 0x28000) ← 物理 0x30000、[0x28000, 0x30000) ← 物理 0x14000），再查单字：三次同一个对象
//   ③ GPU 经整段绑定写 0x4000 个字（0xD0000000 | i）后，CPU 读物理池：物理 0x20000 起 0x2000 个字、物理 0x8000 起 0x2000 个字 = 写的值
//   ④ GPU 经单字读那条解析读 0xC000 = ③ 写的值（0xD0003000）
//   ⑤ CPU 改物理 0x9000 处一个字，不提交：GPU 经整段绑定读虚拟 0x9000 = 新值（同一份内存，不靠提交时重灌）
//   ⑥ 改挂虚拟 [0x8000, 0xC000) ← 物理 0x34000：整段绑定再查，读虚拟 0x8000 起 4 KB = 物理 0x34000 起；单字读 0xC000 与整段同一对象
#include "nvn_mtl_view.h"   // nvn_mtl.m 的声明视图（tools/nvn_mtl_view.py）：nvn_mtl.m 编一次、各单测共用，链 $(NVN_MTL_VIEW_LIB)
#include "nvn_protos.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <signal.h>
#include <pthread.h>
static unsigned checks, failures;
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "FAIL setup %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#define VERIFY(c, ...) do { checks++; int ok_ = !!(c); if (!ok_) failures++; printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)
extern void *h_nvnBootstrapLoader(const char *name);
static void *load(const char *name) { void *e = h_nvnBootstrapLoader(name); REQUIRE(e != NULL); return e; }
#define API(name) ((NVNT_##name)load(#name))
typedef struct { NVNmemoryPool *phys; int64_t poff, voff; uint64_t size; int32_t storage_class, _pad; } t_map_req;   // NVNmappingRequest，0x28 字节
enum { PHYS_SIZE = 0x40000, CMD_SIZE = 4 << 20 };
static NVNdevice device; static NVNqueue queue; static NVNmemoryPool phys, cmd_pool, vp; static NVNcommandBuffer commands;
static uint32_t *pw; static uint8_t *cmd_storage;
static id<MTLComputePipelineState> g_cp, g_wr; static id<MTLCommandQueue> g_tq;
extern int s2a_direct_fault(void *addr, int is_write, void *uctx);   // 写保护缺页：生产里 crash.c 的信号处理先问它；单测不链 crash.c，照它装一个
static void on_fault(int s, siginfo_t *si, void *uc) { if (s2a_direct_fault(si->si_addr, 1, uc)) return; signal(s, SIG_DFL); }
static uint32_t word(uint64_t poff) { return 0xC0000000u | (uint32_t)(poff / 4); }
static void pool_init(NVNmemoryPool *p, void *storage, uint64_t size, int flags) {
    NVNmemoryPoolBuilder pb; API(nvnMemoryPoolBuilderSetDefaults)(&pb); API(nvnMemoryPoolBuilderSetDevice)(&pb, &device);
    API(nvnMemoryPoolBuilderSetStorage)(&pb, storage, size); API(nvnMemoryPoolBuilderSetFlags)(&pb, flags); REQUIRE(API(nvnMemoryPoolInitialize)(p, &pb));
}
static int vmap(NVNmemoryPool *ph, int64_t poff, int64_t voff, uint64_t size) { t_map_req r = {ph, poff, voff, size, 0, 0}; return API(nvnMemoryPoolMapVirtual)(&vp, 1, (const NVNmappingRequest *)&r); }
static uint64_t vaddr(uint64_t voff) { return (uint64_t)(uintptr_t)((const pool_t *)&vp)->mem + voff; }
typedef struct { void *buf; uint64_t off, avail; } hit;
static hit look(uint64_t voff, uint64_t len, uint64_t want) { hit h = {0}; uint64_t gpu; if (!gpu_addr_want(vaddr(voff), len, want, &h.buf, &h.off, &gpu, &h.avail)) h.buf = NULL; return h; }
// 两次查找之间查一次别的池（命令池）：游戏里写绑定和读参数隔着成百上千次别的查找，上一次查到的条目（g_plast）不再指着这段
static void other(void) { void *b; uint64_t o, g, a; REQUIRE(gpu_addr_want((uint64_t)(uintptr_t)cmd_storage + 64, 4, 4, &b, &o, &g, &a)); }
// 在另一条线程上查（地址缓存按线程）：现场写绑定在计算派发的编码线程查、间接参数在绘制的编码线程查，读的那条线程没见过写的那次查找
typedef struct { uint64_t voff, len, want; hit h; } fresh_arg;
static void *fresh_main(void *p) { fresh_arg *a = p; a->h = look(a->voff, a->len, a->want); return NULL; }
static hit look_fresh(uint64_t voff, uint64_t len, uint64_t want) { other(); fresh_arg a = {voff, len, want, {0}}; pthread_t t; REQUIRE(pthread_create(&t, NULL, fresh_main, &a) == 0); pthread_join(t, NULL); return a.h; }
static int run(id<MTLComputePipelineState> p, id<MTLBuffer> a, uint64_t ao, id<MTLBuffer> b, uint64_t bo, uint32_t n) {
    id<MTLCommandBuffer> cb = [g_tq commandBuffer]; id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
    [ce setComputePipelineState:p]; [ce setBuffer:a offset:ao atIndex:0]; if (b) [ce setBuffer:b offset:bo atIndex:1];
    [ce dispatchThreads:MTLSizeMake(n, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)]; [ce endEncoding]; [cb commit]; [cb waitUntilCompleted];
    return cb.status == MTLCommandBufferStatusCompleted;
}
static int gpu_read(hit h, uint64_t skip, uint32_t *out, uint32_t n) {   // GPU 从解析出的缓冲 + 偏移 + skip 拷 n 个字出来
    id<MTLBuffer> dst = [g_dev newBufferWithLength:n * 4 options:MTLResourceStorageModeShared]; memset(dst.contents, 0xA5, n * 4);
    int ok = h.buf && run(g_cp, (__bridge id<MTLBuffer>)h.buf, h.off + skip, dst, 0, n); memcpy(out, dst.contents, n * 4); return ok;
}
static long cmp_phys(const uint32_t *got, uint32_t n, uint64_t poff) { long bad = 0; for (uint32_t i = 0; i < n; i++) bad += got[i] != word(poff + 4ull * i); return bad; }
int main(void) { @autoreleasepool {
    setvbuf(stdout, NULL, _IOLBF, 0); alarm(120);
    { struct sigaction sa = {0}; sa.sa_sigaction = on_fault; sa.sa_flags = SA_SIGINFO; sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL); }
    char dir[256]; snprintf(dir, sizeof dir, "%s/t_nvn_vpool_span.%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid()); mkdir(dir, 0700); setenv("S2A_GAME_DATA", dir, 1);
    NVNdeviceBuilder db; API(nvnDeviceBuilderSetDefaults)(&db); REQUIRE(API(nvnDeviceInitialize)(&device, &db));
    NVNqueueBuilder qb; API(nvnQueueBuilderSetDefaults)(&qb); API(nvnQueueBuilderSetDevice)(&qb, &device); REQUIRE(API(nvnQueueInitialize)(&queue, &qb));
    REQUIRE(posix_memalign((void **)&cmd_storage, 65536, CMD_SIZE) == 0); memset(cmd_storage, 0, CMD_SIZE);
    pool_init(&cmd_pool, cmd_storage, CMD_SIZE, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    REQUIRE(posix_memalign((void **)&pw, 65536, PHYS_SIZE) == 0);
    for (uint64_t o = 0; o < PHYS_SIZE; o += 4) pw[o / 4] = word(o);
    pool_init(&phys, pw, PHYS_SIZE, NVN_MEMORY_POOL_FLAGS_PHYSICAL | NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    REQUIRE(API(nvnCommandBufferInitialize)(&commands, &device)); static uint8_t control[16384]; API(nvnCommandBufferAddControlMemory)(&commands, control, sizeof control);
    memset(&vp, 0, sizeof vp); pool_init(&vp, NULL, 0x40000, NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_GPU_CACHED | NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS);
    REQUIRE(getpagesize() == 16384);
    NSError *er = nil; id<MTLLibrary> lib = [g_dev newLibraryWithSource:@"#include <metal_stdlib>\n"
        "kernel void cp(device const uint *s [[buffer(0)]], device uint *d [[buffer(1)]], uint i [[thread_position_in_grid]]) { d[i] = s[i]; }\n"
        "kernel void wr(device uint *d [[buffer(0)]], uint i [[thread_position_in_grid]]) { d[i] = 0xD0000000u | i; }" options:nil error:&er];
    REQUIRE(lib != nil); g_cp = [g_dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"cp"] error:&er]; REQUIRE(g_cp != nil);
    g_wr = [g_dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"wr"] error:&er]; REQUIRE(g_wr != nil); g_tq = [g_dev newCommandQueue];
    static uint32_t got[0x4000];

    REQUIRE(vmap(&phys, 0x20000, 0, 0x8000)); REQUIRE(vmap(&phys, 0x8000, 0x8000, 0x8000));
    hit whole = look(0, 1, 0x10000); hit one = look_fresh(0xC000, 4, 4);
    VERIFY(whole.buf && whole.avail >= 0x10000, "① 整段绑定 [0, 0x10000) 解析成功、缓冲从偏移起够 0x10000 字节（够 %#llx）", (unsigned long long)whole.avail);
    VERIFY(whole.buf && whole.buf == one.buf && one.off - whole.off == 0xC000, "① 单字读 0xC000 与整段绑定同一个对象（%p / %p）、偏移差 %#llx（期望 0xC000）",
           whole.buf, one.buf, (unsigned long long)(one.off - whole.off));

    REQUIRE(vmap(&phys, 0x30000, 0x20000, 0x8000)); REQUIRE(vmap(&phys, 0x14000, 0x28000, 0x8000));
    hit a1 = look_fresh(0x2C000, 4, 4); hit a2 = look(0x20000, 1, 0x10000); hit a3 = look_fresh(0x2C000, 4, 4);
    VERIFY(a1.buf && a2.buf == a3.buf && a3.off - a2.off == 0xC000, "② 先查单字、再查整段、再查单字：整段 %p、之后的单字 %p（期望同一个），偏移差 %#llx（期望 0xC000）",
           a2.buf, a3.buf, (unsigned long long)(a3.off - a2.off));

    whole = look(0, 1, 0x10000);
    REQUIRE(whole.buf && run(g_wr, (__bridge id<MTLBuffer>)whole.buf, whole.off, nil, 0, 0x4000));
    long bad = 0; for (uint32_t i = 0; i < 0x2000; i++) bad += pw[0x20000 / 4 + i] != (0xD0000000u | i);
    long bad2 = 0; for (uint32_t i = 0; i < 0x2000; i++) bad2 += pw[0x8000 / 4 + i] != (0xD0000000u | (0x2000 + i));
    VERIFY(bad == 0 && bad2 == 0, "③ GPU 经整段绑定写后 CPU 读物理池：物理 0x20000 起不符 %ld、物理 0x8000 起不符 %ld（期望 0 / 0；首字 %#x / %#x）", bad, bad2, pw[0x20000 / 4], pw[0x8000 / 4]);
    one = look_fresh(0xC000, 4, 4);
    VERIFY(gpu_read(one, 0, got, 1) && got[0] == 0xD0003000u, "④ GPU 经单字读解析读虚拟 0xC000 = %#x（期望 0xD0003000）", got[0]);

    pw[0x9000 / 4] = 0x12345678u;
    whole = look(0, 1, 0x10000);
    VERIFY(gpu_read(whole, 0x9000, got, 1) && got[0] == 0x12345678u, "⑤ CPU 改物理 0x9000、不提交：GPU 经整段绑定读虚拟 0x9000 = %#x（期望 0x12345678）", got[0]);

    VERIFY(vmap(&phys, 0x34000, 0x8000, 0x4000), "⑥ 改挂虚拟 [0x8000, 0xC000) ← 物理 0x34000 回成功");
    whole = look(0, 1, 0x10000); one = look_fresh(0xC000, 4, 4);
    bad = gpu_read(whole, 0x8000, got, 0x400) ? cmp_phys(got, 0x400, 0x34000) : -1;
    VERIFY(bad == 0, "⑥ 改挂后读虚拟 0x8000 起 4 KB = 物理 0x34000 起：不符 %ld（期望 0；首字 %#x，期望 %#x）", bad, got[0], word(0x34000));
    VERIFY(whole.buf && whole.buf == one.buf && one.off - whole.off == 0xC000, "⑥ 改挂后单字读 0xC000 与整段同一对象（%p / %p）", whole.buf, one.buf);
    API(nvnMemoryPoolFinalize)(&vp); rmdir(dir);
  }
  printf("%s t_nvn_vpool_span %u/%u（虚拟池跨几段物理内存的绑定：写与读同一对象、同一份物理页，CPU 改写不靠提交、改挂跟上）\n", failures ? "✗" : "✓", checks - failures, checks);
  return failures != 0;
}
