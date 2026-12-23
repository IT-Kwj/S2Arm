// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// gpu_land_eager 悬垂根修回归（D-8EHS / D-2JAX / D-Y3DD / D-SHH4：崩溃报告记作 treg_sweep_gone+0x7b0，反汇编证实是其后一个 static 无符号函数 gpu_land_eager）：
//   0.8.4 新增的 lazy-write 在 gpu_land_eager 的 zn / wn / n 三个循环里，解锁 g_smu 之后仍访问并发释放的池。两类访问：
//     (1) 读【池对象】字段 p->mem（pool_t = 游戏的 NVNmemoryPool，mem 在 +8，崩溃指令 ldr x8,[x26,#8]）——玩家崩点；
//     (2) 读【storage】：gpw_stale(pmem+off) 会 memcpy 读 pmem 指向的池存储（gpw_stale_x → gob_hash_w → span_hash 算 hash）——更深的同类窗口。
//   同一时刻另一线程 nvnMemoryPoolFinalize 该池 → nvn_be_alias_drop_pool 清 g_alias、游戏随后放掉池对象和存储 → 提交线程读悬垂，race-UAF / SIGBUS。
// 两个场景，期望值手算、不由被测实现推出（UAF 有/无是确定判据）：
//   场景一 test_eager_drop（drop 早于确认）：收集完、循环访问池前的固定交错点 g_eager_test_collected 里 drop + free。
//     修前裸读 p->mem → ASan heap-use-after-free；修后解引用全移进 g_smu 内、仅当别名仍登记 g_alias 时做，drop 已清 g_alias → 锁内取不到、整项跳过、零解引用。
//   场景二 test_barrier（drop 在确认后、读 storage 前）：zn 已在 g_smu 内确认别名并把 g_land_rd_inflight 自增、gpw_stale 读 storage 前的固定交错点 g_eager_test_before_gpw 里 drop。
//     修前（DM_TEST_BARRIER_OFF=1 关屏障）：drop 清 g_alias 后不等 inflight、立即 free storage → zn gpw_stale 读悬垂 → ASan heap-use-after-free（红）。
//     修后（开屏障）：drop 清 g_alias 后等 g_land_rd_inflight 归零才 free；zn 读 storage 时它仍在，读完自减、drop 才放 → 零 UAF（绿）。
//   drop 前先 nvnTextureFinalize 清这张贴图的 GPU-owned 登记（g_gpw_own），把本版【不接】屏障的 nvn_be_tex_gpu_owned_since（nvn_ft_poll 路径，下一版再接）隔离在外，单测只量 zn 的 storage 读。
#include "../gfx/nvn/nvn_mtl.m"
#include "../gfx/nvn/nvn_protos.h"
#include <signal.h>
#include <unistd.h>
#include <pthread.h>

extern void *h_nvnBootstrapLoader(const char *name);
int s2a_direct_fault(void *addr, int is_write, void *uctx);
static unsigned checks, failures;
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "SETUP FAIL %s:%d %s\n", __FILE__, __LINE__, #c); exit(2); } } while (0)
#define CHECK(c, ...) do { checks++; int ok_ = !!(c); failures += !ok_; printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)
static void *api(const char *name) { void *p = h_nvnBootstrapLoader(name); REQUIRE(p); return p; }
#define API(name) ((NVNT_##name)api(#name))

enum { POOL_SIZE = 8 << 20, HP_SIZE = 1 << 20 };
static NVNdevice device;
static NVNqueue queue;
static NVNmemoryPool pool;            // 全局池：只给命令缓冲的命令内存用，不 drop
static NVNcommandBuffer commands;
static uint8_t *memory;

static void fault(int s, siginfo_t *si, void *uc) { const int wr = (((ucontext_t *)uc)->uc_mcontext->__es.__esr >> 6) & 1;
    if (s2a_direct_fault(si->si_addr, wr, uc)) return; signal(s, SIG_DFL); }
static void begin_cmd(void) { API(nvnCommandBufferAddCommandMemory)(&commands, &pool, 0, 1 << 20); API(nvnCommandBufferBeginRecording)(&commands); }
static void submit_cmd(void) {
    NVNcommandHandle h = API(nvnCommandBufferEndRecording)(&commands); REQUIRE(h != 0);
    API(nvnQueueSubmitCommands)(&queue, 1, &h); API(nvnQueueFinish)(&queue); REQUIRE(!mtl_last_commit_error());
}
static void clear_rgba8(NVNtexture *t, int w, int h, uint8_t v, uint64_t frame) {
    NVNcopyRegion r = {0, 0, 0, w, h, 1}; const float f = v / 255.0f, c[4] = {f, f, f, f};
    nvn_be_set_frame(frame); begin_cmd(); API(nvnCommandBufferClearTexture)(&commands, t, NULL, &r, c, 15); submit_cmd(); }
static void tick(uint64_t frame) { nvn_be_set_frame(frame); begin_cmd(); submit_cmd(); nvn_be_land_drain(); }

// 要 drop + free 的那个 heap 池与其贴图。池对象用 posix_memalign（崩点读池对象 +8 的 mem 字段，keepopt 注释 nvn_mtl.m 的 pool_t 对齐坑），storage 另开。
static NVNmemoryPool *g_hp;
static uint8_t *g_hp_storage;
static NVNtexture g_ta;
static int g_dropped;

static void drop_full(void) {   // 清 g_gpw_own 隔离 nvn_ft_poll → drop 池清 g_alias（屏障开则等 inflight）→ free 池对象与 storage
    if (g_dropped || !g_hp) return;
    API(nvnTextureFinalize)(&g_ta);               // 清这张贴图的 GPU-owned 登记：nvn_be_tex_gpu_owned_since 查不到、不读（本版不接屏障的点，隔离在外）
    nvn_be_alias_drop_pool(g_hp);                 // 清 g_alias/g_alias_wrote（修后据此跳过）；屏障开时在此等 g_land_rd_inflight 归零
    API(nvnMemoryPoolFinalize)(g_hp);
    free(g_hp); g_hp = NULL;                       // free 池对象 → 修前读 p->mem 是 heap-use-after-free
    free(g_hp_storage); g_hp_storage = NULL;       // free storage → 修前 gpw_stale 读是 heap-use-after-free
    g_dropped = 1;
}
static void collected_cb(void) { drop_full(); }    // 场景一：收集后、循环前（同步；此刻 inflight=0，屏障不卡）

static pthread_t g_drop_thread; static int g_drop_thread_live;
static void *drop_thread_fn(void *a) { (void)a; drop_full(); return NULL; }
static void before_gpw_cb(void) {                  // 场景二：zn 已 +1、gpw_stale 读 storage 前
    if (g_dropped || g_drop_thread_live) return;
    if (atomic_load_explicit(&g_land_barrier_test_off, memory_order_acquire)) {
        drop_full();                               // 修前：屏障关，同步 drop+free；返回后 zn 读已释放 storage → ASan 红
    } else {
        g_drop_thread_live = 1; REQUIRE(!pthread_create(&g_drop_thread, NULL, drop_thread_fn, NULL));
        usleep(3000);                              // 修后：让 drop 清 g_alias、卡进屏障（等 inflight）；storage 受屏障保护，等多久都不会被 free
    }
}

static void setup_pool_tex(int active) {
    g_lazy_off = active ? 1 : 0; g_eager_off = 0; g_dropped = 0; g_drop_thread_live = 0;
    REQUIRE(!posix_memalign((void **)&g_hp_storage, 65536, HP_SIZE)); memset(g_hp_storage, 0, HP_SIZE);
    REQUIRE(!posix_memalign((void **)&g_hp, 64, sizeof *g_hp));
    NVNmemoryPoolBuilder pb; API(nvnMemoryPoolBuilderSetDefaults)(&pb); API(nvnMemoryPoolBuilderSetDevice)(&pb, &device);
    API(nvnMemoryPoolBuilderSetStorage)(&pb, g_hp_storage, HP_SIZE);
    API(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    REQUIRE(API(nvnMemoryPoolInitialize)(g_hp, &pb));

    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D); API(nvnTextureBuilderSetSize2D)(&b, 64, 64);
    API(nvnTextureBuilderSetLevels)(&b, 1); API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
    API(nvnTextureBuilderSetStorage)(&b, g_hp, 0);
    REQUIRE(API(nvnTextureBuilderGetStorageSize)(&b) == 16384);
    memset(&g_ta, 0, sizeof g_ta); REQUIRE(API(nvnTextureInitialize)(&g_ta, &b));
    clear_rgba8(&g_ta, 64, 64, 0x5A, 1000 + 100 * (uint64_t)active);   // GPU 写这张贴图，提交做完
}

// 场景一：drop 早于循环访问。active=1 主动落回（n/ks 循环）、active=0 lazy（zn 循环）。修前读悬垂池对象 → 红；修后据 g_alias 跳过 → 绿。
static void test_eager_drop(int active) {
    setup_pool_tex(active);
    g_eager_test_collected = collected_cb;
    tick(1001 + 100 * (uint64_t)active);
    g_eager_test_collected = NULL;
    CHECK(g_dropped, "%s：收集后交错点被调、池已 drop+free（= 走到了池访问）", active ? "n（主动落回）" : "zn（lazy）");
    CHECK(!g_hp && !g_hp_storage, "%s：收尾干净、无 use-after-free（修后锁内据 g_alias 跳过已 drop 的悬垂池）", active ? "n（主动落回）" : "zn（lazy）");
    if (!g_dropped) API(nvnTextureFinalize)(&g_ta);
}

// 场景二：drop 在 zn 已确认别名并 inflight+1、gpw_stale 读 storage 前。修前（关屏障）读悬垂 storage → 红；修后（开屏障）屏障挡住 → 绿。只走 zn（lazy）。
static void test_barrier(void) {
    setup_pool_tex(0);
    g_eager_test_before_gpw = before_gpw_cb;
    tick(1301);
    g_eager_test_before_gpw = NULL;
    if (g_drop_thread_live) { pthread_join(g_drop_thread, NULL); g_drop_thread_live = 0; }
    CHECK(g_dropped, "zn storage 屏障：读 storage 前交错点被调、池已 drop（= 走到了 gpw_stale）");
    CHECK(!g_hp && !g_hp_storage, "zn storage 屏障：gpw_stale 读的 storage 未被提前 free、无 use-after-free（修后屏障等 inflight 归零才放）");
    if (!g_dropped) API(nvnTextureFinalize)(&g_ta);
}

// 场景三：池对象所在那页已经没了，lazy_tick 不读它（12-23 iOS 0.8.4 / 0.8.5 四份 SIGBUS，崩溃指令 ldr x8,[x26,#8]，反汇编定在 lazy_tick：
//   nvn_dirty_lw_armed 之后读 w.pool->mem；0.8.5 已含上面场景一、二的根修仍崩）。
//   池对象单放一页（客体内存里的 NVNmemoryPool），GPU 写过池里一张贴图，在这张贴图的存储上挂一个只拦写的窗口，再把池对象那页设成不可读，
//   连跑两次 lazy_tick：第一次走「还武装着、只拦写」那支（存储已落好 → 摘陷阱），第二次走「已不武装」那支（摘窗口）。
//   期望：两支都只用建窗口时记下的存储起点，不碰池对象 → 不崩，陷阱摘了、窗口摘了。改前任一支读 w.pool->mem → SIGBUS，整个单测进程崩（红）。
static int lzw_count(const void *pool) { int k = 0; pthread_mutex_lock(&g_lzw_mu); for (uint32_t i = 0; i < g_lzw_n; i++) k += g_lzw[i].pool == pool; pthread_mutex_unlock(&g_lzw_mu); return k; }
static void test_lazy_pool_page_gone(void) {
    const size_t pg = (size_t)getpagesize();
    g_lazy_off = 0; REQUIRE(lazy_on());
    REQUIRE(!posix_memalign((void **)&g_hp_storage, 65536, HP_SIZE)); memset(g_hp_storage, 0, HP_SIZE);
    NVNmemoryPool *po = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); REQUIRE(po != MAP_FAILED);
    NVNmemoryPoolBuilder pb; API(nvnMemoryPoolBuilderSetDefaults)(&pb); API(nvnMemoryPoolBuilderSetDevice)(&pb, &device);
    API(nvnMemoryPoolBuilderSetStorage)(&pb, g_hp_storage, HP_SIZE);
    API(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    REQUIRE(API(nvnMemoryPoolInitialize)(po, &pb));
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D); API(nvnTextureBuilderSetSize2D)(&b, 64, 64);
    API(nvnTextureBuilderSetLevels)(&b, 1); API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
    API(nvnTextureBuilderSetStorage)(&b, po, 0);
    memset(&g_ta, 0, sizeof g_ta); REQUIRE(API(nvnTextureInitialize)(&g_ta, &b));
    clear_rgba8(&g_ta, 64, 64, 0x5A, 1501);   // GPU 写这张贴图：池登记进 g_alias_pool
    gpu_land_x(&(tex_t){.pool = (pool_t *)po, .off = 0, .mem = g_hp_storage, .L.size = 16384}, 2);   // 内容先落好：只拦写的窗口第一轮就该摘陷阱
    REQUIRE(lazy_try((uint64_t)(uintptr_t)po, g_hp_storage, 0, 16384, 0, 1));
    uint64_t id = 0; pthread_mutex_lock(&g_lzw_mu); for (uint32_t i = 0; i < g_lzw_n; i++) if (g_lzw[i].pool == (pool_t *)po) id = g_lzw[i].id; pthread_mutex_unlock(&g_lzw_mu);
    REQUIRE(id && nvn_dirty_lw_armed(id));
    REQUIRE(!mprotect(po, pg, PROT_NONE));   // 游戏放掉了池对象那页
    lazy_tick();                             // 武装着、只拦写
    int armed = nvn_dirty_lw_armed(id);
    lazy_tick();                             // 已不武装
    int left = lzw_count(po);
    REQUIRE(!mprotect(po, pg, PROT_READ | PROT_WRITE));
    CHECK(!armed && !left, "池对象那页不可读时 lazy_tick 两支都不读池对象：陷阱还武装 %d（期望 0）、窗口还在 %d（期望 0）", armed, left);
    API(nvnTextureFinalize)(&g_ta); API(nvnMemoryPoolFinalize)(po);
    free(g_hp_storage); g_hp_storage = NULL; munmap(po, pg);
}

int main(void) { @autoreleasepool {
    struct sigaction sa = {0}; sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO; sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
    const char *bo = getenv("DM_TEST_BARRIER_OFF"); atomic_store(&g_land_barrier_test_off, bo && atoi(bo) != 0);
    NVNdeviceBuilder db; API(nvnDeviceBuilderSetDefaults)(&db); REQUIRE(API(nvnDeviceInitialize)(&device, &db));
    NVNqueueBuilder qb; API(nvnQueueBuilderSetDefaults)(&qb); API(nvnQueueBuilderSetDevice)(&qb, &device); REQUIRE(API(nvnQueueInitialize)(&queue, &qb));
    REQUIRE(!posix_memalign((void **)&memory, 65536, POOL_SIZE)); memset(memory, 0, POOL_SIZE);
    NVNmemoryPoolBuilder pb; API(nvnMemoryPoolBuilderSetDefaults)(&pb); API(nvnMemoryPoolBuilderSetDevice)(&pb, &device);
    API(nvnMemoryPoolBuilderSetStorage)(&pb, memory, POOL_SIZE);
    API(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    REQUIRE(API(nvnMemoryPoolInitialize)(&pool, &pb));
    REQUIRE(API(nvnCommandBufferInitialize)(&commands, &device));
    static uint8_t control[16384]; API(nvnCommandBufferAddControlMemory)(&commands, control, sizeof control);

    printf("[barrier_test_off=%d]\n", (int)atomic_load(&g_land_barrier_test_off));
    test_eager_drop(1);   // n（主动落回）：drop 早于确认
    test_eager_drop(0);   // zn（lazy）：drop 早于确认
    test_barrier();       // zn（lazy）：drop 在确认后、读 storage 前 —— 屏障在这里起作用
    test_lazy_pool_page_gone();   // lazy_tick 不读池对象（池对象那页已经没了）

    API(nvnCommandBufferFinalize)(&commands); API(nvnQueueFinalize)(&queue);
    API(nvnMemoryPoolFinalize)(&pool); API(nvnDeviceFinalize)(&device); free(memory);
    printf("%s t_nvn_eager_drop: %u checks, %u failures\n", failures ? "✗" : "✓", checks, failures);
    return failures ? 1 : 0;
}}
