// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 直连层内部辅助着色器出库（graphics/nvn/nvn_helper.h）：链整份 libnvn.a（-force_load），把 __DATA,s2a_helpers 段里登记的每份源码写成
//   <目录>/nvn_helper_<名>.<源码哈希>.metal（关快速数学的进 <目录>/safe/），graphics/nvn/Makefile 再用 xcrun metal 编成 .metallib
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <sys/stat.h>
int s2a_helpers_export(const char *dir);
int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "用法：nvn_helpers_export <输出目录>\n"); return 2; }
    char safe[4096]; snprintf(safe, sizeof safe, "%s/safe", argv[1]); mkdir(argv[1], 0755); mkdir(safe, 0755);
    int n = s2a_helpers_export(argv[1]);
    if (n <= 0) { fprintf(stderr, "【红】直连层内部辅助库出库失败（%d 份）\n", n); return 1; }
    printf("直连层内部辅助库 %d 份\n", n); return 0;
}
