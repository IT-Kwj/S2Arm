// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 内部辅助着色器登记 / 离线库 / 后台预编 / 现编记数（说明见 nvn_helper.h）。单独一个编译单元、不碰直连层内部状态：
//   GL 层单测只编 gfx/gl/*.m 加本文件也能链（直连层 / Vulkan 层经 libnvn 一起链）
#import "nvn_helper.h"
#include <mach-o/dyld.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "host/dm.h"
#include "../../runtime/include/s2a_qos.h"
#define MLOG(...) s2a_log_line2("[dm] [nvn-helper] " __VA_ARGS__)
static int g_hm3;   // Metal 3 后端：离线库只取 m3/ 子目录（s2a_helpers_set_m3，mtl_init 定后端时设）
void s2a_helpers_set_m3(int m3) { g_hm3 = m3; }
extern s2a_helper g_s2a_helpers_start __asm("section$start$__DATA$s2a_helpers");
extern s2a_helper g_s2a_helpers_end __asm("section$end$__DATA$s2a_helpers");
static pthread_mutex_t g_helper_mu = PTHREAD_MUTEX_INITIALIZER;   // 当场现编那一支：同一份只编一次
static _Atomic uint64_t g_src_sub_n, g_src_sub_ns, g_src_all_n;
void nvn_be_src_compile_stats(uint64_t *sub_n, uint64_t *sub_ns, uint64_t *all_n) { *sub_n = atomic_load(&g_src_sub_n); *sub_ns = atomic_load(&g_src_sub_ns); *all_n = atomic_load(&g_src_all_n); }
static uint64_t helper_now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
// 现编都经这里：crit = 在出图路上（记数），首几次与 2 的幂次打一行带名字
id<MTLLibrary> s2a_src_lib_counted(id<MTLDevice> dev, NSString *src, MTLCompileOptions *o, NSError **e, int crit, const char *what) {
    uint64_t t0 = helper_now();
    id<MTLLibrary> lib = [dev newLibraryWithSource:src options:o error:e];
    uint64_t d = helper_now() - t0; atomic_fetch_add(&g_src_all_n, 1);
    if (crit) { uint64_t n = atomic_fetch_add(&g_src_sub_n, 1) + 1; atomic_fetch_add(&g_src_sub_ns, d);
        if (n <= 8 || !(n & (n - 1))) MLOG("关键线程上现编着色器库 #%llu：%s %.1f ms（正常局期望 0：固定源码的辅助库走离线库 / 会话开头后台预编，nvn_helper.h）",
                                         (unsigned long long)n, what, d / 1e6); }
    return lib;
}
static NSArray<NSString *> *helper_dirs_nvn(void) {   // 同 graphics/metal/gal_core.m helper_dirs，另加 Mac 宿主的 build/nvn/nvn_helpers
    static NSArray *dirs; static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSMutableArray *a = [NSMutableArray array];
        const char *e = getenv("NXGAL_HELPER_DIR"); if (e && *e) [a addObject:@(e)];
        NSString *res = NSBundle.mainBundle.resourcePath; if (res) [a addObject:[res stringByAppendingPathComponent:@"gal_helpers"]];
        char exe[4096]; uint32_t n = sizeof exe; if (_NSGetExecutablePath(exe, &n) == 0) { NSString *d = [@(exe) stringByDeletingLastPathComponent];
            [a addObject:[d stringByAppendingPathComponent:@"gal_helpers"]]; [a addObject:[d stringByAppendingPathComponent:@"nvn/nvn_helpers"]]; }
        dirs = a; });
    return dirs;
}
static id<MTLLibrary> helper_offline_nvn(s2a_helper *h, id<MTLDevice> dev) {
    if (h->src_only) return nil;   // 函数进管线归档：固定现编（nvn_helper.h src_only）
    NSString *f = [NSString stringWithFormat:@"nvn_helper_%s.%016llx.metallib", h->name, (unsigned long long)s2a_helper_hash(s2a_helper_src(h))];
    const char *e = getenv("NXGAL_HELPER_DIR"); NSString *explicit_dir = e && *e ? @(e) : nil;
    for (NSString *d in helper_dirs_nvn()) {
        NSString *dir = g_hm3 && ![d isEqualToString:explicit_dir] ? [d stringByAppendingPathComponent:@"m3"] : d;   // Metal 3 只取兼容子目录（同 gal）
        NSString *p = [dir stringByAppendingPathComponent:f]; if (![NSFileManager.defaultManager fileExistsAtPath:p]) continue;
        NSError *err = nil; id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:p] error:&err];
        if (lib) return lib;
        MLOG("【红】内部辅助库「%s」离线库载不进（%s）：%s", h->name, p.fileSystemRepresentation, err.localizedDescription.UTF8String);
    }
    return nil;
}
static MTLCompileOptions *helper_opts(const s2a_helper *h) { if (!h->safe) return nil; MTLCompileOptions *o = [MTLCompileOptions new]; o.mathMode = MTLMathModeSafe; return o; }
static void helper_settle(s2a_helper *h, id<MTLLibrary> lib, int offline, uint64_t ns) {
    if (lib) h->lib = (void *)CFBridgingRetain(lib); h->offline = (uint8_t)offline; h->ms = (uint32_t)(ns / 1000000); __atomic_store_n(&h->done, 1, __ATOMIC_RELEASE);
}
id<MTLLibrary> s2a_helper_lib(s2a_helper *h, id<MTLDevice> dev, NSError **e) {
    if (!__atomic_load_n(&h->done, __ATOMIC_ACQUIRE)) {
        void *g = __atomic_load_n(&h->grp, __ATOMIC_ACQUIRE);
        if (g) { uint64_t t0 = helper_now(); dispatch_group_wait((__bridge dispatch_group_t)g, DISPATCH_TIME_FOREVER);   // 会话开头后台在载 / 在编：等它（不在本线程现编）
            uint64_t d = helper_now() - t0; if (d >= 1000000) MLOG("内部辅助库「%s」首用时后台预编还没完，等了 %.1f ms", h->name, d / 1e6); }
        else {
            pthread_mutex_lock(&g_helper_mu);
            if (!h->done) { uint64_t t0 = helper_now(); id<MTLDevice> d = dev; id<MTLLibrary> lib = helper_offline_nvn(h, d); int off = lib != nil;
                if (!lib) { char what[96]; snprintf(what, sizeof what, "内部辅助库「%s」（没有离线库、也没预编）", h->name); lib = s2a_src_lib_counted(d, @(s2a_helper_src(h)), helper_opts(h), e, 1, what); }
                helper_settle(h, lib, off, helper_now() - t0); }
            pthread_mutex_unlock(&g_helper_mu);
        }
    }
    id<MTLLibrary> lib = (__bridge id<MTLLibrary>)h->lib;
    if (!lib && e && !*e) *e = [NSError errorWithDomain:@"s2a.helper" code:1 userInfo:@{NSLocalizedDescriptionKey: [NSString stringWithFormat:@"内部辅助库「%s」编不出（见上方日志）", h->name]}];
    return lib;
}
void s2a_helpers_prewarm(id<MTLDevice> dev) {
    static dispatch_once_t once; __block int n = 0, off = 0, so = 0;
    dispatch_once(&once, ^{
        id<MTLDevice> d = dev; dispatch_queue_t q = s2a_qos_global(S2A_QOS_SHADER_PREFETCH);
        for (s2a_helper *h = &g_s2a_helpers_start; h < &g_s2a_helpers_end; h++) {
            if (__atomic_load_n(&h->done, __ATOMIC_ACQUIRE) || h->grp) continue;
            dispatch_group_t g = dispatch_group_create(); __atomic_store_n(&h->grp, (void *)CFBridgingRetain(g), __ATOMIC_RELEASE); n++; so += h->src_only;
            // 先找离线库（只是映射文件，同步做）；没有才交 Metal 异步现编，完成回调里定（同 gal_helper_kick）
            uint64_t t0 = helper_now(); id<MTLLibrary> lib = helper_offline_nvn(h, d);
            if (lib) { helper_settle(h, lib, 1, helper_now() - t0); off++; continue; }
            dispatch_group_enter(g); atomic_fetch_add(&g_src_all_n, 1);
            dispatch_async(q, ^{ [d newLibraryWithSource:@(s2a_helper_src(h)) options:helper_opts(h) completionHandler:^(id<MTLLibrary> l, NSError *err) {
                if (!l) MLOG("【红】内部辅助库「%s」后台预编不出：%s", h->name, err.localizedDescription.UTF8String);
                helper_settle(h, l, 0, helper_now() - t0); dispatch_group_leave(g); }]; });
        }
        MLOG("内部辅助库 %d 份：离线库载入 %d 份、后台预编 %d 份（其中函数进管线归档、固定现编 %d 份；nvn_helper.h：后台预编多于固定现编 = 这个包 / 构建没带离线库）", n, off, n - off, so);
    });
}
void s2a_helpers_counts(int *n, int *offline, int *done, int *src_only) {
    *n = *offline = *done = *src_only = 0;
    for (s2a_helper *h = &g_s2a_helpers_start; h < &g_s2a_helpers_end; h++) { ++*n; *src_only += h->src_only; if (__atomic_load_n(&h->done, __ATOMIC_ACQUIRE)) { ++*done; *offline += h->offline; } }
}
int s2a_helpers_export(const char *dir) {
    int n = 0;
    for (s2a_helper *h = &g_s2a_helpers_start; h < &g_s2a_helpers_end; h++) {
        if (h->src_only) continue;   // 固定现编，不出离线库
        for (s2a_helper *p = &g_s2a_helpers_start; p < h; p++) if (!strcmp(p->name, h->name)) {
            if (!strcmp(s2a_helper_src(p), s2a_helper_src(h))) goto next;   // 同一份登记被两个编译单元收进来（.inc 收两次）：只出一份
            fprintf(stderr, "内部辅助库名字重复、源码不同：%s\n", h->name); return -1; }
        for (const char *c = h->name; *c; c++) if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_')) { fprintf(stderr, "内部辅助库名字只用 [a-z0-9_]：%s\n", h->name); return -1; }
        { char p[4096]; snprintf(p, sizeof p, "%s/%snvn_helper_%s.%016llx.metal", dir, h->safe ? "safe/" : "", h->name, (unsigned long long)s2a_helper_hash(s2a_helper_src(h)));
          FILE *f = fopen(p, "w"); if (!f || fputs(s2a_helper_src(h), f) < 0 || fclose(f)) { fprintf(stderr, "写不出 %s\n", p); return -1; } n++; }
        next:;
    }
    return n;
}
