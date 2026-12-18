// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 大内存池按块用到才包（马车世界缺口 ②，nvn_mtl.m big_pool / big_lookup，照上游参考实现（MIT））。期望按块的规则手算（BIG_S 16 MB、不知道长度给 64 MB、块盖到要读的末尾向上取步长再多一个步长），不由被测实现推出：
//   ① 640 MB 的池登记后：没有任何缓冲条目（大池记录 1 个）
//   ② GPU 查 100 MB + 16 起 64 字节：建 [96, 128) MB 的块，缓冲长 32 MB，偏移 4 MB + 16
//   ③ 同一步长查 100 MB 起 40 MB：与 ② 的块并成 [96, 160) MB（缓冲 64 MB、条目仍 1 条），下表的旧缓冲 1 个等下次提交开头退
//   ④ 查 300 MB 起长度 1（不知道读多远）：[288, 384) MB，96 MB
//   ⑤ CPU 读 500 MB 处（addr_cpu）：给游戏地址本身、不建块（条目数不变）
//   ⑥ 内容：CPU 在 100 MB + 16 写的 16 字节，GPU 经块的缓冲拷出来一样
//   ⑦ 池注销：当时照旧可查（记录 1、块 2、别名 1）；过两次提交（提交序号 +2、pool_reap）后大池记录、块条目、指着旧块的别名都没了
//   ⑩ 池表下标：④ 之前登记一个小池，④ 的块排在池表末尾；删掉小池（末尾那条挪进空位）、再登记一个小池占住块原来的下标后，再查 300 MB 处仍是 ④ 那块缓冲（块表下标跟着改）
//   ⑨ 虚拟池地址别名到块（#1143 nvn_be_pool_alias）：登记 1 条；块被 ③ 并掉后改指新块（同一宿主地址）；池注销后这条也没了
//   ⑧ DM_NVN_POOL_CHUNKS=0（子进程，对照）：登记即建整池一个缓冲，长 640 MB
//   ⑪ ⑫ 块范围里有脏页跟踪设成只读的页时建块：GPU 经块读出 CPU 写的数据、写进的数据落到游戏内存（期望 = CPU 写的常量）
//   ⑬ 浮层「GPU 已分配」不计零拷贝块（#1827，s2a_gpu_alloc_bytes）：② ③ 建块前后，设备总量至少涨 32 + 64 = 96 MB（② 的块被 ③ 替下、仍活着），浮层读数涨不到 1 MB
//   ⑭ 零拷贝缓冲放掉后减回：单建一个 16 MB 的零拷贝缓冲，记账 +16 MB；放掉后回到建前
//   ⑮ Vulkan 前端的入口 mtl_nocopy_buf（hle_vk.m / vk_snap.inc 用）：同一段 32 MB 内存上包两个重叠缓冲 [0, 32) MB、[16, 32) MB——设备总量涨 32 + 16 = 48 MB，
//     浮层读数涨不到 1 MB（这段内存只计一次：在进程实占里，不进 GPU 已分配）；两个都放掉后记账回到建前
//   ⑯ 零拷贝缓冲只有一个建法：nvn_mtl.m 里 newBufferWithBytesNoCopy: 只出现 1 次（nocopy_buf 里），hle_vk.m、vk_snap.inc 里 0 次
//   ⑱ 状态表存取（子进程；快照 gfx_state.bin / 帧录 state.bin）：640 MB 池查出两块 → fr_dump_state → 会话销毁 → fr_restore_state →
//      大池记录 1（整池）、池表 0 条；存之前没查到过的 500 MB 处按长度 1 查：查到、往后可读 ≥ 64 MB、不走地址兜底。反证：nvn_frame_rec.inc 照块写 → 两项红
//   ㉒～㉕ 同一片游戏内存只建一个缓冲对象（12-17 #2696 / D-RX4B：块互不重叠，新查找碰到已有的块就并成一块，旧块下表、下次提交开头退；设备的 GPU 已分配按每个缓冲整块长度记，
//      原先块各自盖到要读的末尾、互相重叠，加长替下的旧块活到池走——iPhone 实机探针：同一片 290 MB 上 18 块记 1152 MB；#2696：写参数与读参数落在两个对象上，Metal 不算依赖）。期望手算：
//      查找 [a, a + n)（长度 1 按 64 MB）要的块 = [a 所在步长起点, a + n 向上取 16 MB 再加 16 MB)，与碰到的块取并集
//   ㉒ 896 MB 池 56 个步长跳着各查一次（步长中间、长度 1，每个要 [16k, 16k + 96) MB）：每次查找后池里的块两两不重叠、合计 ≤ 896 MB，查到的地址、GPU 地址对、往后可读 ≥ 64 MB（或到池尾）；
//      查完合计 896 MB、不重叠（相邻不碰的块不并）；退旧块、两次提交执行完后设备总量比建块前多 ≤ 897 MB。反证：big_lookup 改回只建所在步长的块、不并 → 块重叠、合计远超池长，红
//      （长度 1 的查找经地址缓存：已有块盖住这个地址就直接用它，不再按 64 MB 往后要；新旧做法一样）
//   ㉓ 640 MB 池同一步长读 16、32 … 480 MB（读 n 要 [0, n + 16) MB；上一块已盖到 n 时地址缓存命中、不变）：每次 1 块，长 16、48 … → n + 16，32、64 … → n；查完 1 块 480 MB；
//      退旧块后设备总量比建块前多 ≤ 481 MB（原先替下的旧块活到池走）
//   ㉔ 一址一对象：512 MB 池先查 100 MB 起 10 MB（块 [96, 128)），再查 104 MB 起 40 MB（要 [96, 160)，碰到前一块 → 并成 [96, 160)），再查 100 MB 起 10 MB：
//      两次落到同一个缓冲、与第一次的不同；覆盖 100 MB 处的块条目 1 条；三次的宿主地址 = 游戏地址。反证：不并、另建 → 两个对象，红
//   ㉕ 建在旧块上的缓冲贴图、线性贴图（子进程）：先查 8 MB 处建 [0, 96)，在 8 MB / 9 MB 处建两张贴图（落在这块上）；再查 80 MB 起 40 MB（要 [80, 144)，并成 [0, 144)）；
//      下次提交开头退旧块后再解析：两张都落在 144 MB 的新块上、指着原地址。反证：big_retire_flush 去掉 big_views_retire → 还在 96 MB 旧块上，红
//   反证：s2a_gpu_alloc_bytes 改回只读 currentAllocatedSize → ⑬ ⑮ 红（涨 96 / 48 MB）；nocopy_buf 的 deallocator 不减 → ⑭ ⑮ 红；hle_vk.m 改回直接建 → ⑯ 红
//   反证：去掉 nvn_be_pool_add_body 里登记大池那段 → ① ② ③ ④ 红（整池一个缓冲）；去掉注销时把旧块缓冲算进被放掉的那两行 → ⑨ 注销后 1 条红；去掉 big_new 建块前的 dm_guest_write_prepare → ⑫ 红
#include "nvn_mtl_view.h"   // nvn_mtl.m 的声明视图（tools/nvn_mtl_view.py）：nvn_mtl.m 编一次、各单测共用，链 $(NVN_MTL_VIEW_LIB)
#include <sys/wait.h>

static unsigned checks, failures;
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr,"SETUP FAIL %s:%d %s\n",__FILE__,__LINE__,#c); exit(2); } } while (0)
#define CHECK(c, ...) do { checks++; int ok=!!(c); failures+=!ok; printf("%s ",ok?"✓":"✗"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)
#define MB (1ull << 20)
static int aliases(void) { int n=0; pthread_mutex_lock(&g_mu); for (int i=0;i<g_npool;i++) n+=g_pools[i].alias; pthread_mutex_unlock(&g_mu); return n; }
static int entries_of(const void *mem) { int n=0; pthread_mutex_lock(&g_mu); for (int i=0;i<g_npool;i++) n+=g_pools[i].key==mem; pthread_mutex_unlock(&g_mu); return n; }

static void t_win(uint64_t *b, uint64_t *s) { *b = 0; *s = ~0ull >> 1; }   // ⑱ 地址兜底的客体窗口：全放开（照块写的旧行为下兜底能成，读数才对得上真机）
// ㉕ 建在旧块上的贴图：并块后下次提交开头退掉，再解析落在新块上
static void views_case(void) {
    const uint64_t P = 640*MB; uint8_t *m = NULL; REQUIRE(!posix_memalign((void **)&m, 16*MB, P)); memset(m, 0, 16384); nvn_be_pool_add(m, P);
    pool_t pl = {.magic = MAGIC('P', 'O', 'O', 'L'), .flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED, .mem = m, .size = P};
    tex_t tb, tl; memset(&tb, 0, sizeof tb); memset(&tl, 0, sizeof tl); tb.magic = tl.magic = MAGIC('T', 'E', 'X', 0); tb.serial = nvn_new_serial(); tl.serial = nvn_new_serial();
    tb.d = (nvn_texdesc){.target = 10, .format = NVN_FORMAT_R32UI, .width = 256, .height = 1, .depth = 1, .levels = 1}; tb.pool = &pl; tb.off = 8*MB; tb.mem = m + 8*MB; nvn_tex_layout(&tb.d, &tb.L);
    tl.d = (nvn_texdesc){.target = NVN_TEXTURE_TARGET_2D, .format = NVN_FORMAT_RGBA8, .width = 256, .height = 16, .depth = 1, .levels = 1, .flags = NVN_TEXTURE_FLAGS_LINEAR, .stride = 1024}; tl.pool = &pl; tl.off = 9*MB; tl.mem = m + 9*MB; nvn_tex_layout(&tl.d, &tl.L);
    void *bp; uint64_t off, gpu;
    @autoreleasepool { REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)m + 8*MB, 1, &bp, &off, &gpu)); nvn_be_tex_init(&tb); nvn_be_tex_init(&tl); id<MTLTexture> a = tex_mtl(&tb), b = tex_mtl(&tl); REQUIRE(a && b);
        CHECK(a.buffer.length == 96*MB && b.buffer.length == 96*MB,"㉕ 前提：两张贴图建在 [0, 96) MB 的块上（%llu、%llu MB）",(unsigned long long)(a.buffer.length/MB),(unsigned long long)(b.buffer.length/MB)); }
    @autoreleasepool { REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)m + 80*MB, 40*MB, &bp, &off, &gpu)); }
    nvn_be_sub_begin(); nvn_be_sub_commit();
    @autoreleasepool { id<MTLTexture> a = tex_mtl(&tb), b = tex_mtl(&tl); REQUIRE(a && b);
        CHECK(a.buffer.length == 144*MB && b.buffer.length == 144*MB && (uint8_t *)a.buffer.contents + a.bufferOffset == tb.mem && (uint8_t *)b.buffer.contents + b.bufferOffset == tl.mem,
              "㉕ 并成 [0, 144) MB、下次提交开头退旧块后：缓冲贴图、线性贴图再解析落在 %llu、%llu MB 的块上、指着原地址 %d（期望 144、144、1）",(unsigned long long)(a.buffer.length/MB),(unsigned long long)(b.buffer.length/MB),
              (uint8_t *)a.buffer.contents + a.bufferOffset == tb.mem && (uint8_t *)b.buffer.contents + b.bufferOffset == tl.mem); }
    nvn_be_tex_release(&tb); nvn_be_tex_release(&tl); nvn_be_pool_del(m);
    for (int i = 0; i < 4; i++) @autoreleasepool { nvn_be_sub_begin(); nvn_be_wait(nvn_be_sub_commit(), 10000000000ull); }
    free(m);
}
// 池 m 的块（非别名条目）：个数、缓冲长合计、两两有没有重叠
static void pool_chunks_of(const void *m, int *n, uint64_t *sum, int *overlap) {
    *n = 0; *sum = 0; *overlap = 0; pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_npool; i++) { if (g_pools[i].key != m || g_pools[i].alias) continue; (*n)++; *sum += g_pools[i].buf.length;
        uintptr_t lo = (uintptr_t)g_pools[i].buf.contents, hi = lo + g_pools[i].buf.length;
        for (int j = i + 1; j < g_npool; j++) { if (g_pools[j].key != m || g_pools[j].alias) continue; uintptr_t l2 = (uintptr_t)g_pools[j].buf.contents, h2 = l2 + g_pools[j].buf.length; *overlap |= lo < h2 && l2 < hi; } }
    pthread_mutex_unlock(&g_mu);
}
static void drain_retired(void) { for (int i = 0; i < 3; i++) @autoreleasepool { nvn_be_sub_begin(); nvn_be_wait(nvn_be_sub_commit(), 10000000000ull); } }
static int child(int chunks) {
    alarm(60); unsetenv("NXGAL_BE");
    if (chunks) unsetenv("DM_NVN_POOL_CHUNKS"); else setenv("DM_NVN_POOL_CHUNKS","0",1);
    mtl_init();
    if (chunks == 4) { views_case(); printf("%s t_nvn_big_pool 子进程（并块退视图）：%u 项，%u 项失败\n",failures?"✗":"✓",checks,failures); return failures!=0; }
    const uint64_t SZ = 640 * MB; uint8_t *mem = NULL; REQUIRE(!posix_memalign((void **)&mem, 16*MB, SZ));   // 16 MB 对齐：块按绝对地址取步长，期望好手算
    nvn_be_pool_add(mem, SZ);
    if (chunks == 3) {   // ㉒～㉔ 同一片只建一个缓冲对象
        void *bp; uint64_t off, gpu;
        {   const uint64_t P = 896 * MB; uint8_t *m = NULL; REQUIRE(!posix_memalign((void **)&m, 16*MB, P)); memset(m, 0, 16384); drain_retired(); uint64_t dev0 = (uint64_t)g_dev.currentAllocatedSize; nvn_be_pool_add(m, P);
            int wrong = 0, miss = 0, ovl = 0, over = 0;
            for (int j = 0; j < 56; j++) { int k = j * 23 % 56; @autoreleasepool {   // 56 个步长各查一次步长中间、不知道读多远；每次跳开 368 MB
                uint64_t a = (uint64_t)(uintptr_t)m + (uint64_t)k * 16*MB + 8*MB, rest = P - ((uint64_t)k * 16*MB + 8*MB);
                if (!mtl_gpu_addr(a, 1, &bp, &off, &gpu)) { miss++; continue; }
                id<MTLBuffer> bb = (__bridge id<MTLBuffer>)bp; wrong += (uintptr_t)bb.contents + off != (uintptr_t)a || gpu != bb.gpuAddress + off; (void)rest;
                int n; uint64_t sum; int o; pool_chunks_of(m, &n, &sum, &o); ovl += o; over += sum > P; } }
            int n; uint64_t sum; int o; pool_chunks_of(m, &n, &sum, &o); int full = 0; pthread_mutex_lock(&g_mu); for (int q=0;q<g_nbig;q++) if (g_big[q].mem==m) full = g_big[q].full; pthread_mutex_unlock(&g_mu);
            CHECK(!miss && !wrong,"㉒ 896 MB 池 56 个步长各查一次（长度 1）：查不到 %d、宿主地址或 GPU 地址不对的 %d（期望 0、0）",miss,wrong);
            CHECK(!ovl && !over,"㉒ 每次查找后：块两两重叠的次数 %d、合计超过池长的次数 %d（期望 0、0）",ovl,over);
            CHECK(!o && sum == P,"㉒ 查完：%d 块、合计 %llu MB、两两重叠 %d、整池一块 %s（期望合计 896、不重叠：每个查找要的 [16k, 16k + 96) 并起来盖满全池，相邻不碰的块不并）",n,(unsigned long long)(sum/MB),o,full?"是":"否");
            drain_retired(); uint64_t dd = (uint64_t)g_dev.currentAllocatedSize - dev0;
            CHECK(dd <= P + MB,"㉒ 旧块退完、两次提交执行完：设备总量比建块前多 %llu MB（期望 ≤ 897；原先 56 块重叠 5136）",(unsigned long long)(dd/MB)); }
        {   const uint64_t P = 640 * MB; uint8_t *m = NULL; REQUIRE(!posix_memalign((void **)&m, 16*MB, P)); drain_retired(); uint64_t dev0 = (uint64_t)g_dev.currentAllocatedSize; nvn_be_pool_add(m, P);
            int bad = 0;
            for (uint64_t r = 16; r <= 480; r += 16) { @autoreleasepool {
                if (!mtl_gpu_addr((uint64_t)(uintptr_t)m, r*MB, &bp, &off, &gpu)) { bad++; continue; }
                int n; uint64_t sum; int o; pool_chunks_of(m, &n, &sum, &o); uint64_t L = r % 32 ? r + 16 : r; bad += n != 1 || sum != L*MB || ((__bridge id<MTLBuffer>)bp).length != L*MB || off != 0; } }   // 读 r 要 [0, r + 16)；上一块已盖到 r（r 是 32 的倍数）时地址缓存直接命中，不再并
            int n; uint64_t sum; int o; pool_chunks_of(m, &n, &sum, &o);
            CHECK(!bad && n == 1 && sum == 480*MB,"㉓ 640 MB 池同一步长读 16、32 … 480 MB：不合期望的次数 %d（每次 1 块；读 16、48 … 要并成 n + 16，读 32、64 … 上一块已盖到、不变）；查完 %d 块 %llu MB（期望 0；1 块 480）",bad,n,(unsigned long long)(sum/MB));
            drain_retired(); uint64_t dd = (uint64_t)g_dev.currentAllocatedSize - dev0;
            CHECK(dd <= 481*MB,"㉓ 旧块退完：设备总量比建块前多 %llu MB（期望 ≤ 481；原先最后一块 + 替下的旧块都活到池走）",(unsigned long long)(dd/MB)); }
        {   const uint64_t P = 512 * MB; uint8_t *m = NULL; REQUIRE(!posix_memalign((void **)&m, 16*MB, P)); nvn_be_pool_add(m, P);
            void *b1, *b2, *b3; uint64_t o1, o2, o3;
            REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)m + 100*MB, 10*MB, &b1, &o1, &gpu)); id<MTLBuffer> x1 = (__bridge id<MTLBuffer>)b1; uint64_t l1 = x1.length;
            REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)m + 104*MB, 40*MB, &b2, &o2, &gpu));
            REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)m + 100*MB, 10*MB, &b3, &o3, &gpu));
            id<MTLBuffer> x2 = (__bridge id<MTLBuffer>)b2, x3 = (__bridge id<MTLBuffer>)b3; int cover = 0;
            pthread_mutex_lock(&g_mu); for (int i = 0; i < g_npool; i++) if (g_pools[i].key == m && !g_pools[i].alias && g_pools[i].lo <= (uintptr_t)m + 100*MB && (uintptr_t)m + 100*MB < g_pools[i].hi) cover++; pthread_mutex_unlock(&g_mu);
            CHECK(l1 == 32*MB && x2 == x3 && x1 != x2 && x2.length == 64*MB && cover == 1,"㉔ 一址一对象：第一次块 %llu MB；并块后两次同一缓冲 %d、与第一次不同 %d、长 %llu MB；覆盖 100 MB 处的块条目 %d（期望 32；1、1、64；1）",
                  (unsigned long long)(l1/MB),x2 == x3,x1 != x2,(unsigned long long)(x2.length/MB),cover);
            CHECK((uint8_t *)x1.contents + o1 == m + 100*MB && (uint8_t *)x2.contents + o2 == m + 104*MB && (uint8_t *)x3.contents + o3 == m + 100*MB,"㉔ 三次的宿主地址 = 游戏地址"); }
        printf("%s t_nvn_big_pool 子进程（一址一对象）：%u 项，%u 项失败\n",failures?"✗":"✓",checks,failures); return failures!=0;
    }
    if (chunks == 2) {   // ⑱ 状态表（快照 gfx_state.bin / 帧录 state.bin）存取大池：存整池一条、不存块
        g_adhoc_win = t_win;
        void *bp0; uint64_t off0, gpu0; REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)mem + 100*MB + 16, 64, &bp0, &off0, &gpu0));
        REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)mem + 300*MB, 1, &bp0, &off0, &gpu0));
        char path[256]; snprintf(path, sizeof path, "%s/t_nvn_big_pool.%d.bin", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", getpid());
        REQUIRE(entries_of(mem)==2 && fr_dump_state(path));
        REQUIRE(!nvn_be_shutdown_session()); nvn_be_begin_session();
        int ntex = 0; REQUIRE(fr_restore_state(path, &ntex)); unlink(path);
        uint64_t ad0 = atomic_load(&g_adhoc_n);
        { pthread_mutex_lock(&g_mu); int nb = g_nbig, ne = g_npool; uintptr_t blo = nb ? g_big[0].lo : 0, bhi = nb ? g_big[0].hi : 0; pthread_mutex_unlock(&g_mu);
          CHECK(nb==1 && ne==0 && blo==(uintptr_t)mem && bhi==(uintptr_t)mem + SZ,"⑱ 放回后：大池记录 %d、池表 %d 条、记录范围 %s（期望 1、0、整池 640 MB；照块写则记录 0、池表 2 条）",nb,ne,blo==(uintptr_t)mem && bhi==(uintptr_t)mem + SZ?"整池":"不对"); }
        void *bp1; uint64_t off1, gpu1; int got = mtl_gpu_addr((uint64_t)(uintptr_t)mem + 500*MB + 0xbf00, 1, &bp1, &off1, &gpu1);   // 存之前没查到过的一段，不知道读多远
        uint64_t room = got ? ((__bridge id<MTLBuffer>)bp1).length - off1 : 0;
        CHECK(got && room >= 64*MB && atomic_load(&g_adhoc_n)==ad0,"⑱ 放回后查没碰过的 500 MB 处（长度 1）：查到 %d、往后可读 %llu MB、走地址兜底 %llu 次（期望 1、≥ 64、0；照块写则兜底 1 次、可读不到 64 KB）",got,(unsigned long long)(room/MB),(unsigned long long)(atomic_load(&g_adhoc_n)-ad0));
        printf("%s t_nvn_big_pool 子进程（状态表存取）：%u 项，%u 项失败\n",failures?"✗":"✓",checks,failures); return failures!=0;
    }
    if (!chunks) {
        pthread_mutex_lock(&g_mu); uint64_t len = 0; int n = 0; for (int i=0;i<g_npool;i++) if (g_pools[i].key==mem) { n++; len = g_pools[i].buf.length; } int nb = g_nbig; pthread_mutex_unlock(&g_mu);
        CHECK(nb==0 && n==1 && len==SZ,"⑧ DM_NVN_POOL_CHUNKS=0：大池记录 %d（期望 0）、整池缓冲 %d 个长 %llu MB（期望 1 个 640）",nb,n,(unsigned long long)(len/MB));
        printf("%s t_nvn_big_pool 子进程（DM_NVN_POOL_CHUNKS=0）：%u 项，%u 项失败\n",failures?"✗":"✓",checks,failures); return failures!=0;
    }
    { pthread_mutex_lock(&g_mu); int nb = g_nbig; pthread_mutex_unlock(&g_mu);
      CHECK(nb==1 && entries_of(mem)==0,"① 640 MB 池登记后：大池记录 %d（期望 1）、缓冲条目 %d（期望 0）",nb,entries_of(mem)); }
    void *bp; uint64_t off, gpu;
    uint64_t dev0 = (uint64_t)g_dev.currentAllocatedSize, hud0 = s2a_gpu_alloc_bytes();
    REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)mem + 100*MB + 16, 64, &bp, &off, &gpu));
    id<MTLBuffer> b1 = (__bridge id<MTLBuffer>)bp;
    CHECK(b1.length==32*MB && off==4*MB+16 && entries_of(mem)==1,"② 查 100 MB+16 起 64 字节：块缓冲 %llu MB（期望 32）、偏移 %#llx（期望 %#llx）、条目 %d（期望 1）",(unsigned long long)(b1.length/MB),(unsigned long long)off,(unsigned long long)(4*MB+16),entries_of(mem));
    const uint64_t VA = 0x10000100000ull; int aok = nvn_be_pool_alias(VA, 64, (uint64_t)(uintptr_t)mem + 100*MB + 16);   // ⑨ 虚拟池地址别名到 ② 的块（#1143）
    CHECK(aok && aliases()==1,"⑨ 虚拟池地址别名到 ② 的块：登记 %d、别名条目 %d（期望 1、1）",aok,aliases());
    REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)mem + 100*MB, 40*MB, &bp, &off, &gpu));
    id<MTLBuffer> b2 = (__bridge id<MTLBuffer>)bp; int nold; pthread_mutex_lock(&g_mu); nold = (int)g_big[0].old.count; pthread_mutex_unlock(&g_mu);
    CHECK(b2.length==64*MB && off==4*MB && entries_of(mem)==1 && nold==1,"③ 同步长查 100 MB 起 40 MB：缓冲 %llu MB（期望 64）、偏移 %#llx（期望 %#llx）、条目 %d（期望 1）、旧缓冲 %d（期望 1）",(unsigned long long)(b2.length/MB),(unsigned long long)off,(unsigned long long)(4*MB),entries_of(mem),nold);
    { void *vb; uint64_t vo, vg; int got = mtl_gpu_addr(VA, 64, &vb, &vo, &vg);   // ⑨ 并块后别名改指新块（偏移按缓冲起点差平移），不再指着下表的旧块
      CHECK(got && (__bridge id<MTLBuffer>)vb == b2 && (uint8_t *)b2.contents + vo == mem + 100*MB + 16 && aliases()==1,"⑨ ③ 并块后虚拟池地址：落到新块 %d、宿主地址对 %d、别名条目 %d（期望 1、1、1）",
            got && (__bridge id<MTLBuffer>)vb == b2, got && (uint8_t *)b2.contents + vo == mem + 100*MB + 16, aliases()); }
    { uint64_t dd = (uint64_t)g_dev.currentAllocatedSize - dev0, dh = s2a_gpu_alloc_bytes() - hud0;
      CHECK(dd >= 96*MB && dh < MB,"⑬ ② ③ 建块：设备总量涨 %llu MB（期望 ≥ 96）、浮层 GPU 已分配涨 %llu KB（期望 < 1024，零拷贝块不计）",(unsigned long long)(dd/MB),(unsigned long long)(dh>>10)); }
    { uint64_t z0 = atomic_load(&g_nocopy_bytes), z1; uint8_t *m16 = NULL; REQUIRE(!posix_memalign((void **)&m16, 16384, 16*MB));
      @autoreleasepool { id<MTLBuffer> nb = nocopy_buf(m16, 16*MB, nil); REQUIRE(nb); z1 = atomic_load(&g_nocopy_bytes); nb = nil; }
      uint64_t z2 = atomic_load(&g_nocopy_bytes);
      CHECK(z1 - z0 == 16*MB && z2 == z0,"⑭ 单建 16 MB 零拷贝缓冲：记账 +%llu MB（期望 16）；放掉后与建前差 %lld 字节（期望 0）",(unsigned long long)((z1-z0)/MB),(long long)(z2-z0));
      free(m16); }
    { uint8_t *m32 = NULL; REQUIRE(!posix_memalign((void **)&m32, 16384, 32*MB)); uint64_t z0 = atomic_load(&g_nocopy_bytes), d0, d1, h0, h1;
      @autoreleasepool { d0 = (uint64_t)g_dev.currentAllocatedSize; h0 = s2a_gpu_alloc_bytes();
        id<MTLBuffer> x = (__bridge_transfer id<MTLBuffer>)mtl_nocopy_buf(m32, 32*MB), y = (__bridge_transfer id<MTLBuffer>)mtl_nocopy_buf(m32 + 16*MB, 16*MB); REQUIRE(x && y);
        d1 = (uint64_t)g_dev.currentAllocatedSize; h1 = s2a_gpu_alloc_bytes(); x = nil; y = nil; }
      uint64_t z2 = atomic_load(&g_nocopy_bytes);
      CHECK(d1 - d0 == 48*MB && h1 - h0 < MB && z2 == z0,"⑮ Vulkan 入口包两个重叠缓冲（32 + 16 MB）：设备总量涨 %llu MB（期望 48）、浮层涨 %llu KB（期望 < 1024）、放掉后记账差 %lld 字节（期望 0）",
            (unsigned long long)((d1-d0)/MB),(unsigned long long)((h1-h0)>>10),(long long)(z2-z0));
      free(m32); }
    { static const char *const fs[3] = {"nvn_mtl.m","../vk/hle_vk.m","../vk/vk_snap.inc"}; static const int want[3] = {1,0,0}; int got[3], same = 1;
      char dir[1024]; snprintf(dir, sizeof dir, "%s", __FILE__); char *sl = strrchr(dir, '/'); if (sl) *sl = 0; else snprintf(dir, sizeof dir, ".");
      for (int i = 0; i < 3; i++) { char p[1200]; snprintf(p, sizeof p, "%s/../gfx/nvn/%s", dir, fs[i]); NSString *t = [NSString stringWithContentsOfFile:@(p) encoding:NSUTF8StringEncoding error:nil]; REQUIRE(t);
        got[i] = (int)[t componentsSeparatedByString:@"newBufferWithBytesNoCopy:"].count - 1; same &= got[i] == want[i]; }
      CHECK(same,"⑯ 零拷贝缓冲只有一个建法：nvn_mtl.m %d 处（期望 1）、hle_vk.m %d 处、vk_snap.inc %d 处（期望 0、0）",got[0],got[1],got[2]); }
    uint8_t *small = NULL; REQUIRE(!posix_memalign((void **)&small, 16384, 65536)); nvn_be_pool_add(small, 65536);   // ⑩：块建在它之后、排在末尾
    REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)mem + 300*MB, 1, &bp, &off, &gpu));
    id<MTLBuffer> b3 = (__bridge id<MTLBuffer>)bp;
    CHECK(b3.length==96*MB && off==12*MB && entries_of(mem)==2,"④ 查 300 MB 起长度 1：缓冲 %llu MB（期望 96）、偏移 %#llx（期望 %#llx）、条目 %d（期望 2）",(unsigned long long)(b3.length/MB),(unsigned long long)off,(unsigned long long)(12*MB),entries_of(mem));
    { pthread_mutex_lock(&g_mu); int is = -1, last_is_b3 = g_npool > 0 && g_pools[g_npool - 1].buf == b3; for (int i = 0; i < g_npool; i++) if (g_pools[i].key == small) is = i;
      REQUIRE(is >= 0 && last_is_b3); pool_remove_at(is); pthread_mutex_unlock(&g_mu);
      uint8_t *small2 = NULL; REQUIRE(!posix_memalign((void **)&small2, 16384, 65536)); nvn_be_pool_add(small2, 65536);   // 新池占住块原来的下标（末尾）
      REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)mem + 300*MB, 1, &bp, &off, &gpu));
      CHECK((__bridge id<MTLBuffer>)bp == b3 && off == 12*MB && entries_of(mem) == 2, "⑩ 删掉排在前面的小池（④ 的块挪进它的位置）后再查 300 MB 处：同一块缓冲 %d、偏移 %#llx（期望 1、%#llx）、条目 %d（期望 2，不另建）",
            (__bridge id<MTLBuffer>)bp == b3, (unsigned long long)off, (unsigned long long)(12*MB), entries_of(mem)); }
    const uint8_t *c = addr_cpu((uint64_t)(uintptr_t)mem + 500*MB, 4);
    CHECK(c==mem+500*MB && entries_of(mem)==2,"⑤ CPU 读 500 MB 处：给游戏地址本身 %d、条目 %d（期望 2，不建块）",c==mem+500*MB,entries_of(mem));
    { uint32_t pat[4]={0x11223344,0x55667788,0x99aabbcc,0xddeeff00}; memcpy(mem+100*MB+16,pat,16);
      REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)mem + 100*MB + 16, 16, &bp, &off, &gpu)); id<MTLBuffer> src=(__bridge id<MTLBuffer>)bp;
      id<MTLBuffer> dst=[g_dev newBufferWithLength:16 options:MTLResourceStorageModeShared]; id<MTLCommandQueue> q=[g_dev newCommandQueue];
      id<MTLCommandBuffer> cb=[q commandBuffer]; id<MTLBlitCommandEncoder> be=[cb blitCommandEncoder];
      [be copyFromBuffer:src sourceOffset:off toBuffer:dst destinationOffset:0 size:16]; [be endEncoding]; [cb commit]; [cb waitUntilCompleted];
      CHECK(!memcmp(dst.contents,pat,16),"⑥ GPU 经块的缓冲拷出 CPU 写的 16 字节：一致 %d",!memcmp(dst.contents,pat,16)); }
    // ⑪ ⑫ 块范围里有被脏页跟踪设成只读的页（上传过的贴图存储）时建块：GPU 读、写这块缓冲都要落到游戏内存（11-19：建块时范围里有只读页，GPU 写整块无声丢失）
    { nvn_dirty_add_range(mem, SZ); uint8_t *ro = mem + 196*MB, *in = mem + 200*MB, *outp = mem + 204*MB;   // 同在 [192, 208) MB 这一步长
      const uint32_t pin[4]={0x0badf00d,0x12345678,0x9abcdef0,0x0f1e2d3c}, pout[4]={0xcafebabe,0x31415926,0x27182818,0x16180339}; memcpy(in,pin,16); memset(outp,0,16);
      nvn_dirty_protect(ro, nvn_dirty_page_size());
      CHECK(nvn_dirty_page_armed(nvn_dirty_span(ro, 1), ro),"⑪ 前提：196 MB 那页已设只读（脏页跟踪）");
      REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)in, 16, &bp, &off, &gpu)); id<MTLBuffer> ch=(__bridge id<MTLBuffer>)bp; uint64_t base=(uint64_t)((uintptr_t)in - off);
      CHECK(base <= (uint64_t)(uintptr_t)ro && (uint64_t)(uintptr_t)ro < base + ch.length,"⑪ 前提：新建的块盖住那页只读页（块 [%+lld, +%llu MB)）",(long long)(base - (uint64_t)(uintptr_t)mem)/(long long)MB,(unsigned long long)(ch.length/MB));
      id<MTLBuffer> dst=[g_dev newBufferWithLength:16 options:MTLResourceStorageModeShared], src=[g_dev newBufferWithBytes:pout length:16 options:MTLResourceStorageModeShared];
      id<MTLCommandQueue> q=[g_dev newCommandQueue]; id<MTLCommandBuffer> cb=[q commandBuffer]; id<MTLBlitCommandEncoder> be=[cb blitCommandEncoder];
      [be copyFromBuffer:ch sourceOffset:off toBuffer:dst destinationOffset:0 size:16];
      [be copyFromBuffer:src sourceOffset:0 toBuffer:ch destinationOffset:off + 4*MB size:16]; [be endEncoding]; [cb commit]; [cb waitUntilCompleted];
      CHECK(cb.status==MTLCommandBufferStatusCompleted && !memcmp(dst.contents,pin,16),"⑪ GPU 经这块读 CPU 写的 16 字节：一致 %d（命令缓冲状态 %ld）",!memcmp(dst.contents,pin,16),(long)cb.status);
      CHECK(!memcmp(outp,pout,16),"⑫ GPU 经这块写的 16 字节落到游戏内存：一致 %d（读回 %08x…，期望 %08x…）",!memcmp(outp,pout,16),((uint32_t *)outp)[0],pout[0]);
      nvn_dirty_remove_range(mem); }
    nvn_be_pool_del(mem);
    { pthread_mutex_lock(&g_mu); int nb = g_nbig; pthread_mutex_unlock(&g_mu);   // 注销按回放顺序：游戏释放后再过两次提交才回收（pool_reap），期间照旧可查
      CHECK(nb==1 && entries_of(mem)==3 && aliases()==1,"⑦ 刚注销：大池记录 %d、块条目 %d、别名 %d（期望 1、3、1：[96, 160)、[288, 384)、⑪ 的 [192, 224) 三块，到期前照旧可查）",nb,entries_of(mem),aliases()); }
    pthread_mutex_lock(&g_mu); g_sub_serial += 2; pool_reap(0, 0); pthread_mutex_unlock(&g_mu);   // 过两次提交：nvn_be_sub_begin 里回收的那一步（它本身要配对的提交收尾，这里直接走回收）
    { pthread_mutex_lock(&g_mu); int nb = g_nbig; pthread_mutex_unlock(&g_mu);
      CHECK(nb==0 && entries_of(mem)==0,"⑦ 池注销：大池记录 %d、块条目 %d（期望都 0）",nb,entries_of(mem)); }
    CHECK(aliases()==0,"⑨ 池注销后：别名条目 %d（期望 0：别名指着池的块，块到期下表时一并下表）",aliases());
    // ⑰ 进程内重开一局（会话关 → 开）后大池记录要清（D-Q349 等 8 份诊断「insertObject:atIndex: object cannot be nil」，都在重开后的那局）：期望手写——
    //   重开前登记一个 640 MB 大池、查 100 MB 处建块；重开后大池记录 0；同一块内存重新登记、查同一处建块、再按 40 MB 查（加长）都成功、条目 1、旧块缓冲 1。
    //   旧实现：重开后大池记录仍 1，块表指着旧池表下标，重新登记后查同一处直接用旧下标读新表，加长时把空缓冲塞进 old 抛异常
    { uint8_t *m2 = NULL; REQUIRE(!posix_memalign((void **)&m2, 16*MB, SZ)); nvn_be_pool_add(m2, SZ);
      REQUIRE(mtl_gpu_addr((uint64_t)(uintptr_t)m2 + 100*MB, 64, &bp, &off, &gpu));
      REQUIRE(!nvn_be_shutdown_session()); nvn_be_begin_session();
      pthread_mutex_lock(&g_mu); int nb = g_nbig; pthread_mutex_unlock(&g_mu);
      CHECK(nb==0,"⑰ 重开后大池记录 %d（期望 0）",nb);
      nvn_be_pool_add(m2, SZ);
      int a1 = mtl_gpu_addr((uint64_t)(uintptr_t)m2 + 100*MB, 64, &bp, &off, &gpu), a2 = mtl_gpu_addr((uint64_t)(uintptr_t)m2 + 100*MB, 40*MB, &bp, &off, &gpu);
      pthread_mutex_lock(&g_mu); int nold = g_nbig ? (int)g_big[0].old.count : -1; nb = g_nbig; pthread_mutex_unlock(&g_mu);
      CHECK(a1 && a2 && nb==1 && entries_of(m2)==1 && nold==1,"⑰ 重开后同一块内存重新登记：查 %d、加长 %d、大池记录 %d、条目 %d、旧块缓冲 %d（期望 1 1 1 1 1）",a1,a2,nb,entries_of(m2),nold); }
    printf("%s t_nvn_big_pool 子进程（缺省）：%u 项，%u 项失败\n",failures?"✗":"✓",checks,failures);
    return failures!=0;
}
int main(int argc, char **argv) { @autoreleasepool {
    setvbuf(stdout,NULL,_IOLBF,0);
    if (argc==3 && !strcmp(argv[1],"--child")) return child(atoi(argv[2]));
    unsigned bad=0; static const char *const modes[5]={"1","0","2","3","4"};   // "3" = ㉒～㉔，"4" = ㉕
    for (int m=0; m<5; m++) {
        fflush(NULL); pid_t pid=fork(); REQUIRE(pid>=0);
        if (!pid) { execl(argv[0],argv[0],"--child",modes[m],(char *)NULL); _exit(127); }
        int st=0; pid_t w; do { w=waitpid(pid,&st,0); } while (w<0 && errno==EINTR); REQUIRE(w==pid);
        bad+=!(WIFEXITED(st) && WEXITSTATUS(st)==0);
    }
    printf("%s t_nvn_big_pool：缺省 / DM_NVN_POOL_CHUNKS=0 / 状态表存取 / 一址一对象 / 并块退视图五个子进程，%u 个不过（大内存池按块用到才包）\n",bad?"✗":"✓",bad);
    return bad!=0;
} }
