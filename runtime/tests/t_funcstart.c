// 地址越过最近有名符号时找真正所在函数（runtime/include/s2a_funcstart.h）单测。12-21 iOS 闪退记成 treg_sweep_gone+0x7b0，
//   实际在它后面无符号的 static 函数 gpu_land_eager 里。这里照原样造一对：导出函数 t_fs_named 后面紧跟 static 的 t_fs_hidden，
//   链接后去掉局部符号（Mac strip -x，同发布物；Linux 只导出全局符号 -rdynamic），dladdr 对 t_fs_hidden 里的地址只能给出 t_fs_named。
//   期望起点 = 程序里直接取的 &t_fs_hidden，不经起点表推。
// 另带文件模式（负对照用发布原件）：t_funcstart <Mach-O 文件> <库内偏移> → 按 VM 布局装进内存，打印该偏移所在函数起点（库内偏移）
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "s2a_funcstart.h"
static int count, fail;
#define EXPECT(name, want, got) do { long long w_ = (long long)(want), g_ = (long long)(got); count++; if (w_ != g_) { fail++; printf("✗ %s：期望 %#llx → 读到 %#llx\n", name, w_, g_); } else printf("✓ %s\n", name); } while (0)
#define EXPECT_S(name, want, got) do { count++; if (strcmp((want), (got))) { fail++; printf("✗ %s：期望 %s → 读到 %s\n", name, (want), (got)); } else printf("✓ %s：%s\n", name, (got)); } while (0)

volatile int t_fs_sink;
__attribute__((noinline, used, visibility("default"))) int t_fs_named(int x) { for (int i = 0; i < x; i++) t_fs_sink += i * 3; return t_fs_sink; }
__attribute__((noinline, used)) static int t_fs_hidden(int x) { for (int i = 0; i < x; i++) t_fs_sink ^= i * 7 + 1; for (int i = 0; i < x; i++) t_fs_sink += i; return t_fs_sink; }
int (*volatile t_fs_keep)(int) = t_fs_hidden;

static int file_mode(const char *path, uint64_t off) {
    FILE *f = fopen(path, "rb"); if (!f) { perror(path); return 2; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *file = malloc((size_t)n); if (!file || fread(file, 1, (size_t)n, f) != (size_t)n) return 2; fclose(f);
    if (s2a_fs_u32(file) != 0xfeedfacfu) { fprintf(stderr, "不是 64 位 Mach-O（胖包先 lipo -thin arm64）\n"); return 2; }
    uint32_t ncmds = s2a_fs_u32(file + 16); const uint8_t *lc = file + 32; uint64_t text = UINT64_MAX, top = 0;
    for (uint32_t i = 0; i < ncmds; i++, lc += s2a_fs_u32(lc + 4)) if (s2a_fs_u32(lc) == 0x19 && memcmp(lc + 8, "__PAGEZERO", 10)) {
        uint64_t va = s2a_fs_u64(lc + 24), vs = s2a_fs_u64(lc + 32); if (va < text) text = va; if (va + vs > top) top = va + vs; }
    uint8_t *img = calloc(1, (size_t)(top - text)); if (!img) return 2;
    lc = file + 32;
    for (uint32_t i = 0; i < ncmds; i++, lc += s2a_fs_u32(lc + 4)) if (s2a_fs_u32(lc) == 0x19 && memcmp(lc + 8, "__PAGEZERO", 10))
        memcpy(img + (s2a_fs_u64(lc + 24) - text), file + s2a_fs_u64(lc + 40), (size_t)s2a_fs_u64(lc + 48));
    uintptr_t s;
    if (!s2a_func_start(img, (uintptr_t)img + off, &s)) { printf("查不到起点\n"); return 1; }
    printf("%#llx 所在函数起点 %#llx（函数内 +%#llx）\n", (unsigned long long)off, (unsigned long long)(s - (uintptr_t)img), (unsigned long long)(off - (s - (uintptr_t)img)));
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3) return file_mode(argv[1], strtoull(argv[2], NULL, 0));
    uintptr_t hid = (uintptr_t)t_fs_keep, nam = (uintptr_t)t_fs_named, a = hid + 8, s = 0;
    Dl_info di; memset(&di, 0, sizeof di);
    EXPECT("dladdr 认得这个地址", 1, dladdr((void *)a, &di) != 0);
    // 前提：static 函数没有名字。Mach-O 的 dladdr 就近挂到前面的导出函数上（发布物里的误导就是这样来的）；
    //   ELF（glibc / bionic）按符号长度判，越过 t_fs_named 的长度就不给名字。两种之外（比如给出 t_fs_hidden）= 局部符号没去掉，后面不说明问题
    const char *got_nm = di.dli_sname ? di.dli_sname : "(无名)";
#if defined(__APPLE__)
    EXPECT_S("前提：dladdr 把 static 函数里的地址挂到前面的导出函数上", "t_fs_named", got_nm);
#else
    EXPECT_S("前提：dladdr 对 static 函数里的地址不给名字（ELF 按符号长度判）", "(无名)", got_nm);
#endif
    EXPECT("前提：导出函数在 static 函数前面", 1, nam < hid);
    EXPECT("越界：判出地址不在 t_fs_named 里", 1, s2a_func_unnamed(&di, a, &s));
    EXPECT("越界：真正所在函数起点 = &t_fs_hidden", hid, s);
    char b[200], want[200];
    s2a_func_unnamed_text(&di, a, s, "宿主", b, sizeof b);
    const char *lib = strrchr(di.dli_fname, '/') ? strrchr(di.dli_fname, '/') + 1 : di.dli_fname;
    if (di.dli_sname) snprintf(want, sizeof want, "无符号函数@%s+%#llx+0x8（宿主；最近有名符号「t_fs_named」已越界）", lib, (unsigned long long)(hid - (uintptr_t)di.dli_fbase));
    else snprintf(want, sizeof want, "无符号函数@%s+%#llx+0x8（宿主；无有名符号）", lib, (unsigned long long)(hid - (uintptr_t)di.dli_fbase));
    EXPECT_S("人读写法", want, b);
    EXPECT("人读写法不含空格（分诊按空白切 pc 字段）", 0, strchr(b, ' ') != NULL);
    Dl_info dn; memset(&dn, 0, sizeof dn); dladdr((void *)(nam + 4), &dn);
    EXPECT("有名函数里的地址：照 dladdr 的名字读", 0, s2a_func_unnamed(&dn, nam + 4, &s));
    EXPECT("有名函数里的地址：起点表也给出它自己", 1, s2a_func_start(dn.dli_fbase, nam + 4, &s) && s == nam);
    EXPECT("起点：函数第一条指令就是它自己", 1, s2a_func_start(di.dli_fbase, hid, &s) && s == hid);
    EXPECT("映像头不认得：查不到（不乱读）", 0, s2a_func_start("\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", a, &s));
    printf("%s t_funcstart：%d 项，红 %d\n", fail ? "✗" : "✓", count, fail);
    return fail != 0;
}
