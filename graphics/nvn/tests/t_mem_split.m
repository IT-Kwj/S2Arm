// 显存拆账的按类拆与前 10 大（[mem_split] / [mem_top]，nvn_mem_detail）。含生产 nvn_mtl.m 源码（同 t_fi_link.m 写法），在真 Metal 设备上建四个已知对象，
//   跑一次拆账、读回日志行。期望按对象的建法手写（尺寸取 Metal 给的 allocatedSize / size，那是输入，不是被测实现算的）：
//   ① 私有渲染目标贴图 4096x4096 RGBA8（进驻留集）→ 类「贴图」、驻留 = 已分配、用途「渲染目标」、属主 residency
//   ② 共享缓冲 96 MB（进驻留集），只写前 40 MB → 类「缓冲」、已分配 96 MB、驻留 40 MB（逐页 mincore）、用途「无主」、属主 residency
//   ③ 等待复用的回收堆 80 MB（rh_wait）→ 类「放置堆」、用途「回收贴图堆（等待复用）」、属主 heaps——原先不在任何属主表里，整块漏算
//   ④ 共享块稀疏堆 72 MB，页表里 32 页有块（32 × 64 KB = 2 MB）→ 类「稀疏堆」、放了块的 2 MB、用途「游戏稀疏贴图的块存储」、属主 heaps；
//      [mem_split] 稀疏堆 1 个、已分配 = 这个堆的 size、共享块堆放了块的 2 MB
#include <stdint.h>
#include <fcntl.h>
#ifndef MEM_SPLIT_SOURCE
#define MEM_SPLIT_SOURCE "../gfx/nvn/nvn_mtl.m"
#endif
#include MEM_SPLIT_SOURCE

static unsigned checks, failures;
#define CHECK(c, ...) do { checks++; int ok=!!(c); failures+=!ok; printf("%s ",ok?"PASS":"FAIL"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while(0)

static NSString *line_with(NSArray<NSString *> *lines, NSString *a, NSString *b) {
    for (NSString *l in lines) if ([l containsString:a] && (!b || [l containsString:b])) return l;
    return nil;
}

int main(void) { @autoreleasepool {
    setenv("DM_PSO_MANIFEST", "off", 1); setenv("DM_PSO_ARCHIVE", "0", 1); setenv("DM_NVN_MEM_DETAIL", "1", 1);
    mtl_init();
    if (!g_dev) { printf("没有 Metal 设备——环境未就绪\n"); return 75; }
    g_sub_thread = pthread_self(); atomic_store(&g_sub_thread_set, 1);   // 拆账只在提交线程上跑
    // ①
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4096 height:4096 mipmapped:NO];
    td.storageMode = MTLStorageModePrivate; td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> rt = [g_dev newTextureWithDescriptor:td]; res_add(rt);
    // ②
    const size_t BUF = 96u << 20, TOUCH = 40u << 20;
    id<MTLBuffer> buf = [g_dev newBufferWithLength:BUF options:MTLResourceStorageModeShared]; memset(buf.contents, 1, TOUCH); res_add(buf);
    // ③
    MTLHeapDescriptor *hd = [MTLHeapDescriptor new]; hd.storageMode = MTLStorageModePrivate; hd.size = 80u << 20;
    hd.type = g_m3 ? MTLHeapTypeAutomatic : MTLHeapTypePlacement;
    id<MTLHeap> rh = [g_dev newHeapWithDescriptor:hd]; rh_wait(rh);
    // ④
    MTLHeapDescriptor *sd = [MTLHeapDescriptor new]; sd.storageMode = MTLStorageModePrivate; sd.size = 72u << 20; sd.type = MTLHeapTypePlacement;
    id<MTLHeap> sh = [g_dev newHeapWithDescriptor:sd];
    stx_heap *sx = calloc(1, sizeof *sx); sx->heap = (void *)CFBridgingRetain(sh); for (int k = 0; k < 32; k++) sx->ref[k] = 1;
    pthread_mutex_lock(&g_stx_mu); g_stx_heaps = realloc(g_stx_heaps, sizeof *g_stx_heaps * (g_stx_nheaps + 1)); g_stx_heaps[g_stx_nheaps++] = sx; pthread_mutex_unlock(&g_stx_mu);
    CHECK(rt && buf && rh && sh, "四个对象都建出来（贴图 %d 缓冲 %d 回收堆 %d 稀疏堆 %d）", !!rt, !!buf, !!rh, !!sh);

    // 拆账写 fd 2：临时接到文件，跑完读回
    char path[] = "/tmp/t_mem_split_XXXXXX"; int fd = mkstemp(path), saved = dup(2); fflush(stderr); dup2(fd, 2);
    nvn_mem_detail(300);
    fflush(stderr); dup2(saved, 2); close(saved); close(fd);
    NSString *log = [NSString stringWithContentsOfFile:@(path) encoding:NSUTF8StringEncoding error:nil] ?: @""; unlink(path);
    NSArray<NSString *> *lines = [log componentsSeparatedByString:@"\n"];

    unsigned long long rt_mb = rt.allocatedSize >> 20, rh_mb = rh.size >> 20, sh_mb = sh.size >> 20;
    NSString *l1 = line_with(lines, [NSString stringWithFormat:@"贴图 %llu MB 驻留 %llu MB：4096x4096x1", rt_mb, rt_mb], @"用途=渲染目标 属主=residency");
    CHECK(l1 != nil, "① 渲染目标贴图：贴图 %llu MB 驻留 %llu MB、用途=渲染目标、属主=residency → %s", rt_mb, rt_mb, l1 ? "有这行" : "没有");
    NSString *l2 = line_with(lines, @"缓冲 96 MB 驻留 40 MB：长 100663296", @"用途=无主（只在驻留集 / 待放 / 视图表） 属主=residency");
    CHECK(l2 != nil, "② 共享缓冲：缓冲 96 MB 驻留 40 MB、用途=无主、属主=residency → %s", l2 ? "有这行" : "没有");
    NSString *l3 = line_with(lines, [NSString stringWithFormat:@"放置堆 %llu MB 驻留 %llu MB：堆类型", rh_mb, rh_mb], @"放了块的 - 用途=回收贴图堆（等待复用） 属主=heaps");
    CHECK(l3 != nil, "③ 等待复用的回收堆：放置堆 %llu MB、用途=回收贴图堆、属主=heaps → %s", rh_mb, l3 ? "有这行" : "没有");
    NSString *l4 = line_with(lines, [NSString stringWithFormat:@"稀疏堆 %llu MB 驻留 %llu MB：堆类型", sh_mb, sh_mb], @"放了块的 2 MB 用途=游戏稀疏贴图的块存储 属主=heaps");
    CHECK(l4 != nil, "④ 共享块稀疏堆：稀疏堆 %llu MB、放了块的 2 MB、用途=游戏稀疏贴图的块存储、属主=heaps → %s", sh_mb, l4 ? "有这行" : "没有");
    NSString *ls = line_with(lines, @"[mem_split] F300", nil);
    NSString *want = [NSString stringWithFormat:@"稀疏堆 1 个 %llu / %llu（共享块堆放了块的 2 MB）", sh_mb, sh_mb];
    CHECK(ls && [ls containsString:want], "[mem_split] 稀疏堆 1 个 %llu / %llu、放了块的 2 MB → %s", sh_mb, sh_mb, ls ? ls.UTF8String : "没有这行");
    if (failures) { printf("拆账原文：\n%s\n", log.UTF8String); printf("✗ t_mem_split：%u 项，%u 项不符\n", checks, failures); return 1; }
    printf("✓ t_mem_split：%u 项，0 项不符\n", checks);
    return 0;
} }
