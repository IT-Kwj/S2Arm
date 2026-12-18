// 驻留集按来源统计（#1117：只被驻留集留着的纹理一局涨约 2 GB，要分清是哪一处加进去后再没移出）。含生产 nvn_mtl.m 源码（同 t_link_restart.m 写法）。期望按语义手写：
//   来源 9001 加 3 个各 64 KB 的缓冲、来源 9002 加 1 个 64 KB；移出 9001 的 2 个、9002 的 1 个 →
//   本窗口：removed 3（line 9001: 2, line 9002: 1）；当前驻留：只剩 line 9001 一个（9002 归零不列）
//   下一窗口什么都不做：removed 0、当前驻留仍是 line 9001: 1（当前驻留不随窗口清零）
//   负对照：旧实现这一行没有「resident by adding line」与按来源的移出
//   按个数（大池长局 64 KB 小共享缓冲涨了看不出来源）：再由来源 9003 加 6 个 4 KB、来源 9004 加 1 个 8 MB → 按字节的前四 9004 排第一；
//     按个数的前四 9003（6 个）排第一（初始化时别处也加了几个对象，其余名次不断言）。负对照：旧实现没有「most objects by adding line」
//   只记自己有存储的字节（D-MN9Q 12-18：拆账分项合计是 Metal 合计的 3–4 倍）：来源 9005 加 64 KB 缓冲 + 它上面的 2D 行贴图 + 那张贴图的格式视图 + 一个 64 KB 零拷贝缓冲，
//     期望来源 9005 当前驻留 4 个、字节 = 那个 64 KB 缓冲自己的 allocatedSize；全移出后归零。负对照：旧实现按每个对象的 allocatedSize 记，四个都算（≥ 4 × 64 KB）
#ifndef RES_SITE_SOURCE
#define RES_SITE_SOURCE "../gfx/nvn/nvn_mtl.m"
#endif
#include RES_SITE_SOURCE
#include "s2a_t_result.h"

static unsigned checks, failures;
#define CHECK(c, ...) do { checks++; int ok=!!(c); failures+=!ok; printf("%s ",ok?"PASS":"FAIL"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while(0)

int main(void) { @autoreleasepool {
    setenv("DM_PSO_MANIFEST","off",1); setenv("DM_PSO_ARCHIVE","0",1);
    mtl_init();
    char s[1400]; nvn_be_res_stats(s, sizeof s);   // 清掉初始化时的窗口
    id<MTLBuffer> a[3], b;
    for (int i = 0; i < 3; i++) { a[i] = [g_dev newBufferWithLength:65536 options:MTLResourceStorageModeShared]; res_add_at(a[i], 9001, "pkg_upload_"); }
    b = [g_dev newBufferWithLength:65536 options:MTLResourceStorageModeShared]; res_add_at(b, 9002, "t_other");
    res_remove(a[0]); res_remove(a[1]); res_remove(b);
    nvn_be_res_stats(s, sizeof s); printf("%s\n", s);
    CHECK(strstr(s, "removed 3 (line 9001: 2, line 9002: 1)") != NULL, "本窗口按来源移出：9001 两个、9002 一个");
    char want[128]; snprintf(want, sizeof want, "line 9001: 1, %.0f MB", a[2].allocatedSize / 1048576.0);
    CHECK(strstr(s, "resident by adding line (") && strstr(s, want) && !strstr(strstr(s, "resident by adding line"), "line 9002"), "当前驻留：只剩来源 9001 一个（%s），9002 已归零不列", want);
    nvn_be_res_stats(s, sizeof s); printf("%s\n", s);
    CHECK(strstr(s, "removed 0 ()") && strstr(s, want), "下一窗口：没有移出；当前驻留不随窗口清零（仍是 %s）", want);
    { id<MTLBuffer> c[6], d = [g_dev newBufferWithLength:8u << 20 options:MTLResourceStorageModeShared];
      for (int i = 0; i < 6; i++) { c[i] = [g_dev newBufferWithLength:4096 options:MTLResourceStorageModeShared]; res_add_at(c[i], 9003, "t_other"); }
      res_add_at(d, 9004, "t_other");
      nvn_be_res_stats(s, sizeof s); printf("%s\n", s);
      const char *by_b = strstr(s, "resident by adding line ("), *by_n = strstr(s, "most objects by adding line (");
      CHECK(by_b && strncmp(by_b + strlen("resident by adding line ("), "line 9004: 1", 12) == 0, "按字节：8 MB 的来源 9004 排第一");
      CHECK(by_n && strncmp(by_n + strlen("most objects by adding line ("), "line 9003: 6", 12) == 0,
            "按个数：6 个小缓冲的来源 9003 排第一（按字节它排不到前面；旧实现没有这一段）"); }
    {   // 显存拆账（12-03 D-FPJC ①）：按建它的函数归类。期望按 ms_cat 的约定手写；每个来源记下第一次加它的函数名，移出（传 NULL）不清名字
        CHECK(ms_cat("pool_res") == MS_NOCOPY && ms_cat("gmem_scan") == MS_NOCOPY && ms_cat("gmem_map") == MS_NOCOPY && ms_cat("up_tex_src") == MS_NOCOPY,
              "归类：池缓冲三处（建池 / 原始池表按需 / 兜底常驻）与上传源 → 零拷贝（原始池表那两处漏归时宿主多算约 170 MB）");
        CHECK(ms_cat("pkg_upload_") == MS_PKG && ms_cat("tex_mtl_") == MS_TEX && ms_cat("tex_upgrade") == MS_UPG, "归类：随包贴图 / 游戏贴图 / 升级根");
        CHECK(ms_cat("fb_snap_shape") == MS_OTHER && ms_cat(NULL) == MS_OTHER, "归类：其余与没记名字的 → 其他");
        int k1 = -1; for (int k = 0; k < RS_SITES; k++) if (g_rs_live[k].line == 9001) k1 = k;
        CHECK(k1 >= 0 && g_rs_live[k1].fn && !strcmp(g_rs_live[k1].fn, "pkg_upload_") && g_rs_live[k1].n == 1,
              "来源 9001 记下函数名 pkg_upload_，移出 2 个后剩 1 个、名字还在（得 %s，%lld 个）", k1 >= 0 && g_rs_live[k1].fn ? g_rs_live[k1].fn : "无", k1 >= 0 ? (long long)g_rs_live[k1].n : -1LL);
    }
    {   // 只记自己有存储的字节
        id<MTLBuffer> own = [g_dev newBufferWithLength:65536 options:MTLResourceStorageModeShared];
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Uint width:64 height:64 mipmapped:NO];
        d.resourceOptions = own.resourceOptions; d.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
        id<MTLTexture> rows = [own newTextureWithDescriptor:d offset:0 bytesPerRow:1024];
        id<MTLTexture> view = [rows newTextureViewWithPixelFormat:MTLPixelFormatRGBA32Float];
        void *mem = NULL; posix_memalign(&mem, 16384, 65536);
        id<MTLBuffer> nc = nocopy_buf(mem, 65536, ^(void *q, NSUInteger l) { (void)l; free(q); });
        res_add_at(own, 9005, "t_other"); res_add_at(rows, 9005, "t_other"); res_add_at(view, 9005, "t_other"); res_add_at(nc, 9005, "t_other");
        int k5 = -1; for (int k = 0; k < RS_SITES; k++) if (g_rs_live[k].line == 9005) k5 = k;
        CHECK(rows && view && nc && k5 >= 0 && g_rs_live[k5].n == 4 && g_rs_live[k5].bytes == (int64_t)own.allocatedSize,
              "缓冲 + 缓冲上的贴图 + 贴图视图 + 零拷贝缓冲：4 个、只记缓冲自己的 %llu 字节（得 %lld 个 %lld 字节）",
              (unsigned long long)own.allocatedSize, k5 >= 0 ? (long long)g_rs_live[k5].n : -1LL, k5 >= 0 ? (long long)g_rs_live[k5].bytes : -1LL);
        res_remove(view); res_remove(rows); res_remove(nc); res_remove(own);
        CHECK(k5 >= 0 && g_rs_live[k5].n == 0 && g_rs_live[k5].bytes == 0, "全移出后来源 9005 归零（加减两头算出同一个数）");
    }
    printf("t_res_site：%u 项，失败 %u\n", checks, failures);
    return S2A_T_RESULT("t_res_site", failures);
} }
