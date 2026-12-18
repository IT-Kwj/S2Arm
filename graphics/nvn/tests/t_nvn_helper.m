// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 直连层内部辅助着色器（graphics/nvn/nvn_helper.h）：离线库 / 会话开头后台预编 / 出图路上现编记数。
//   用法：t_nvn_helper <离线库目录 | 空目录> <源码里登记的不同名字数（Makefile 按 S2A_HELPER 登记 grep 出，不经被测实现）> <off | none>
//   off ：目录 = make mac-helpers 的产物。期望 目录里 .metallib 份数 = 登记名字数；mtl_init 后每份都已定且来自离线库；源码现编 0 次
//   none：目录为空。期望 离线库 0 份；后台预编把每份都编出（现编次数 = 段里份数）；这些都不在出图路上，关键线程现编 0 次
//   两种都再验：nvn_be_sub_begin 之后在提交线程上现编一份游戏着色器，关键线程现编 +1
#import <Metal/Metal.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
void mtl_init(void); void nvn_be_sub_begin(void);
void s2a_helpers_counts(int *n, int *offline, int *done, int *src_only);
void nvn_be_src_compile_stats(uint64_t *sub_n, uint64_t *sub_ns, uint64_t *all_n);
id<MTLLibrary> s2a_src_lib(id<MTLDevice> dev, NSString *src, MTLCompileOptions *o, NSError **e);
static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s ", ok_ ? "✓" : "✗"); printf(__VA_ARGS__); printf("\n"); if (!ok_) fails++; } while (0)
int main(int argc, char **argv) {
    if (argc != 5) { fprintf(stderr, "用法：t_nvn_helper <目录> <出离线库的名字数> <固定现编的名字数> <off|none>\n"); return 2; }
    alarm(180);   // 后台预编 33 份在本机约十几秒；卡住按超时红
    const char *dir = argv[1]; int want = atoi(argv[2]), want_src = atoi(argv[3]), off = !strcmp(argv[4], "off");
    setenv("NXGAL_HELPER_DIR", dir, 1);
    if (off) {
        int files = 0; DIR *d = opendir(dir); struct dirent *e;
        while (d && (e = readdir(d))) { size_t l = strlen(e->d_name); if (l > 9 && !strcmp(e->d_name + l - 9, ".metallib") && !strncmp(e->d_name, "nvn_helper_", 11)) files++; }
        if (d) closedir(d);
        CHECK(want > 0 && files == want, "出库：目录里 nvn_helper_*.metallib %d 份（期望 = 源码登记的不同名字 %d 个）", files, want);
    }
    mtl_init();
    int n, offline, done, so;
    for (int i = 0; i < 1500; i++) { s2a_helpers_counts(&n, &offline, &done, &so); if (done == n) break; usleep(100000); }
    uint64_t sub, sub_ns, all; nvn_be_src_compile_stats(&sub, &sub_ns, &all);
    CHECK(n >= want + want_src && done == n, "段里 %d 份（期望 ≥ %d + %d：同一个 .inc 收进两个编译单元算两份），已定 %d 份（期望全部）", n, want, want_src, done);
    CHECK(want_src > 0 && so == want_src, "函数进管线归档、固定现编 %d 份（期望 = 源码里 S2A_HELPER_SRC 登记 %d 个）", so, want_src);
    if (off) {
        CHECK(offline == n - so, "离线库载入 %d 份（期望 %d：固定现编的 %d 份不走离线库）", offline, n - so, so);
        CHECK(all == (uint64_t)so, "源码现编 %llu 次（期望 %d：只有固定现编的，会话开头后台编）", (unsigned long long)all, so);
    } else {
        CHECK(offline == 0, "离线库载入 %d 份（期望 0：目录空）", offline);
        CHECK(all == (uint64_t)n, "后台预编现编 %llu 次（期望 = 段里 %d 份）", (unsigned long long)all, n);
    }
    CHECK(sub == 0, "出图路上现编 %llu 次（期望 0：会话开头都在后台）", (unsigned long long)sub);
    nvn_be_sub_begin();
    NSError *err = nil; id<MTLLibrary> l = s2a_src_lib(nil, @"#include <metal_stdlib>\nkernel void k_t(device uint *b [[buffer(0)]]) { b[0] = 1; }\n", nil, &err);
    uint64_t sub2; nvn_be_src_compile_stats(&sub2, &sub_ns, &all);
    CHECK(l && sub2 == sub + 1 && sub_ns > 0, "提交线程上现编一份：出图路上计数 %llu → %llu（期望 +1）、用时 %.2f ms（期望 > 0）", (unsigned long long)sub, (unsigned long long)sub2, sub_ns / 1e6);
    printf("%s 内部辅助着色器（%s）：%d 项不符\n", fails ? "✗" : "✓", off ? "离线库" : "无离线库、后台预编", fails);
    return fails ? 1 : 0;
}
