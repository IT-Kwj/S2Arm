// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 直连层 / GL / Vulkan 前端的内部辅助着色器（源码固定、与游戏无关：格式转换 / 缩放拷贝、清除、解压、调格式、上屏后处理……）一处登记、离线出库。
// 为什么（12-17 iPhone 上一款大型 3D 游戏 4/4 局）：缩放拷贝头一次用时在提交线程上 newLibraryWithSource 现编，提交墙钟 430–542 ms、自己 CPU 只有 25 ms
//   （在等 Metal 编译服务），开菜单 / 存档截缩略图那一帧掉成 0.5 秒；这类路不走管线归档，长帧统计也不计。
// 做法（同渲染器 graphics/metal/gal_core.m 的内部辅助库）：
//   · 登记：用到的地方写 S2A_HELPER(变量, "名", 源码)（函数内 static 也行），进 __DATA,s2a_helpers 段；不维护中央表，链进来的都在段里。
//   · 出库：tools/nvn_helpers_export（graphics/nvn/Makefile）把段里每份源码写成 nvn_helper_<名>.<源码 FNV-1a 64>.metal，
//     xcrun metal 编成 .metallib（Metal 4 根目录 + Metal 3 的 m3/），iOS 壳拷进 App 的 gal_helpers/（pack/shell_build.sh），Mac 宿主在 build/nvn/nvn_helpers/。
//   · 运行时（s2a_helper_lib）：内存里有就用 → 离线库按源码哈希找 → 会话开头后台预编（s2a_helpers_prewarm，离线库缺时）在编就等它 → 都没有才当场现编（记数）。
//   · 记数：辅助库用到时才当场现编（没离线库、没预编）一律算「关键线程现编」，直连层游戏着色器在提交线程上现编也算（nvn_be_src_compile_stats），
//     长帧统计（hle_nvn.c [longframe]）与 frames.tsv @src_sub 打出来；正常局期望 0。
#pragma once
#import <Metal/Metal.h>
#include <stdint.h>

typedef struct s2a_helper {
    const char *name;        // 唯一（出库时查重），只用 [a-z0-9_]
    const char *src;         // 完整 MSL（编译期常量）；为空时用 mk() 拼（源码由几段常量运行时拼成的，如曲面细分）
    const char *(*mk)(void);
    void *lib;               // 运行时：已有的库（CFBridgingRetain 持有）
    void *grp;               // 运行时：后台预编 / 载入的 dispatch_group（首用等它）
    uint8_t safe;            // 关快速数学编（MTLMathModeSafe / -fno-fast-math，如 FSR 要 IEEE NaN）
    uint8_t src_only;        // 函数会进管线归档（随包 / 本机）：固定现编、不出离线库。Metal 归档按函数字节码认，xcrun metal 出的离线库字节码和现编不同，
                             //   旧归档（随包的、玩家本机的）里这些管线就全不中、要重编（12-17 实测：同源两次现编互相命中，离线库 0/4 命中；
                             //   网格空片元跨进程：main 写法建的归档，本支取函数命中、改走离线库不中）。仍在会话开头后台预编。只给真进归档（有归档键）的用
    uint8_t done, offline;   // 运行时：已定（lib 可能为空 = 编不出）、来自离线库
    uint32_t ms;             // 运行时：载入 / 编译用时（ms）
} s2a_helper;
// no_sanitize("address")：按数组走这一节（getsectiondata），地址消毒器会在每条前后塞保护区，走到第二条就越界（12-17 门禁 asan 单测 nvn_sd_cap / nvn_tensor_treg 崩在 s2a_helpers_prewarm）
#define S2A_HELPER_AT __attribute__((used, section("__DATA,s2a_helpers"), aligned(8), no_sanitize("address")))
#define S2A_HELPER(var, nm, s) S2A_HELPER_AT static s2a_helper var = {nm, s, 0, 0, 0, 0, 0, 0, 0, 0}
#define S2A_HELPER_SAFE(var, nm, s) S2A_HELPER_AT static s2a_helper var = {nm, s, 0, 0, 0, 1, 0, 0, 0, 0}
#define S2A_HELPER_MK(var, nm, fn) S2A_HELPER_AT static s2a_helper var = {nm, 0, fn, 0, 0, 0, 0, 0, 0, 0}
#define S2A_HELPER_SRC(var, nm, s) S2A_HELPER_AT static s2a_helper var = {nm, s, 0, 0, 0, 0, 1, 0, 0, 0}   // 函数进管线归档的（见 src_only）

static inline const char *s2a_helper_src(s2a_helper *h) { return h->src ? h->src : (h->src = h->mk()); }
static inline uint64_t s2a_helper_hash(const char *s) { uint64_t h = 1469598103934665603ull; for (; *s; s++) { h ^= (uint8_t)*s; h *= 1099511628211ull; } return h; }

// 取辅助库（dev 必给）；编不出返回 nil、*e 为原因
id<MTLLibrary> s2a_helper_lib(s2a_helper *h, id<MTLDevice> dev, NSError **e);
// 会话开头（mtl_init）后台把段里所有辅助库载入 / 编好；已开始的不重复。Metal 3 后端先 s2a_helpers_set_m3(1)
void s2a_helpers_prewarm(id<MTLDevice> dev);
void s2a_helpers_set_m3(int m3);
// 段里登记了几份、其中已定的、已定里来自离线库的、固定现编的（src_only）（单测 / 诊断用；同一份源码被两个编译单元收进来会各算一份）
void s2a_helpers_counts(int *n, int *offline, int *done, int *src_only);
// 出库：段里每份写成 <dir>/nvn_helper_<名>.<哈希>.metal（关快速数学的写进 <dir>/safe/）；返回份数，名字重复 / 写不出返回 -1
int s2a_helpers_export(const char *dir);
// 直连层运行时现编游戏着色器（非固定源码）也走这里：在提交线程上的记数
id<MTLLibrary> s2a_src_lib(id<MTLDevice> dev, NSString *src, MTLCompileOptions *o, NSError **e);   // 在 nvn_mtl.m（要知道是不是提交线程）
// 现编一份并记数：crit = 在出图路上；what = 日志里的名字
id<MTLLibrary> s2a_src_lib_counted(id<MTLDevice> dev, NSString *src, MTLCompileOptions *o, NSError **e, int crit, const char *what);
// 关键线程上现编的次数与累计毫秒（提交线程上的游戏着色器 + 用到时才当场现编的辅助库，不论哪条线程：都在出图路上）；全部现编次数
void nvn_be_src_compile_stats(uint64_t *sub_n, uint64_t *sub_ns, uint64_t *all_n);
