// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 手机出包装库段的文件搬动与退回（接口与约定见 ios/onphone_install.h）
#import <Foundation/Foundation.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "onphone_install.h"

static NSString *const kNewProg = @"new-prog.txt";   // trash 里：这次挪进游戏库 program/ 的版本目录名，一行一个（先记后挪）
static NSString *const kNewData = @"new-data";       // trash 里：新资源包要换进 / 已换进游戏库（先记后挪；第一次装没有旧资源包时，靠它把新的挪回工作目录）

// why 上屏（出包页失败原因）：只放系统已本地化的错误描述（错误里带着路径），同改动前
static int ferr(NSError *e, char *why, size_t wn) {
    snprintf(why, wn, "%s", e.localizedDescription.UTF8String ?: "?"); return 1;
}
static BOOL exists(NSString *p) { return [NSFileManager.defaultManager fileExistsAtPath:p]; }

// 已装好 = catalogue.json 已从 srcProg 换出去、且没有待换的资源包（只有资源包、没有程序包的一单：资源包换进去就算装好）
static BOOL committed(const s2a_opi_paths *p) {
    return !exists([p->srcProg stringByAppendingPathComponent:@"catalogue.json"]) && !exists(p->staged) && !exists(p->srcRoot);
}

int s2a_opi_rollback(const s2a_opi_paths *p, char *why, size_t wn) {
    NSFileManager *fm = NSFileManager.defaultManager; NSError *e = nil; int moved = 0;
    if (!exists(p->trash)) return 0;
    if (committed(p)) { [fm removeItemAtPath:p->trash error:nil]; return 0; }
    // ① 程序目录：这次挪进去的挪回 srcProg，换下来的旧目录放回原位
    NSString *jn = [p->trash stringByAppendingPathComponent:kNewProg];
    NSArray *news = [[NSString stringWithContentsOfFile:jn encoding:NSUTF8StringEncoding error:nil] componentsSeparatedByString:@"\n"] ?: @[];
    for (NSString *n in news) {
        if (!n.length) continue;
        NSString *d = [p->dstProg stringByAppendingPathComponent:n], *s = [p->srcProg stringByAppendingPathComponent:n];
        if (!exists(d)) continue;   // 记了还没挪（被杀在两步之间）
        [fm createDirectoryAtPath:p->srcProg withIntermediateDirectories:YES attributes:nil error:nil];
        if (exists(s) || ![fm moveItemAtPath:d toPath:s error:&e]) return -(ferr(e, why, wn));
    }
    for (NSString *n in [fm contentsOfDirectoryAtPath:p->trash error:nil]) {
        if (![n hasPrefix:@"prog-"]) continue;
        NSString *d = [p->dstProg stringByAppendingPathComponent:[n substringFromIndex:5]];
        [fm createDirectoryAtPath:p->dstProg withIntermediateDirectories:YES attributes:nil error:nil];
        if (exists(d) || ![fm moveItemAtPath:[p->trash stringByAppendingPathComponent:n] toPath:d error:&e]) return -(ferr(e, why, wn));
        moved++;
    }
    // ② 资源包：新资源包若已换进去，挪回 staged（续跑重装用）；旧资源包放回原位
    NSString *old = [p->trash stringByAppendingPathComponent:@"data"], *nd = [p->trash stringByAppendingPathComponent:kNewData];
    if (exists(nd) && exists(p->dstData) && !exists(p->staged)) {   // 新资源包已换进去：挪回 staged（续跑重装用；放弃时随工作目录删）
        [fm createDirectoryAtPath:p->staged.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
        if (![fm moveItemAtPath:p->dstData toPath:p->staged error:&e]) return -(ferr(e, why, wn));
        moved++;
    }
    if (exists(old)) {
        if (exists(p->dstData) || ![fm moveItemAtPath:old toPath:p->dstData error:&e]) return -(ferr(e, why, wn));
        moved++;
    }
    [fm removeItemAtPath:jn error:nil]; [fm removeItemAtPath:nd error:nil];
    return moved ? 1 : 0;
}

int s2a_opi_install(const s2a_opi_paths *p, s2a_opi_ready_fn ready, s2a_opi_progress_fn progress, int fail_at, long *parts, char *why, size_t wn) {
    NSFileManager *fm = NSFileManager.defaultManager; NSError *e = nil; int rc = 0; long np = 0;
    char rw[512];
    if (s2a_opi_rollback(p, rw, sizeof rw) < 0) { snprintf(why, wn, "%s", rw); return 1; }   // 上次被杀在半路、退不回去
    [fm createDirectoryAtPath:p->trash withIntermediateDirectories:YES attributes:nil error:nil];
#define FAIL_AT(n) do { if (fail_at == (n)) { snprintf(why, wn, "test fault at step %d", (n)); rc = 1; goto undo; } } while (0)
    // ① 资源包：产物根 → staged（写清单）→ 换下游戏库里的旧资源包（旧的进 trash/data）
    if (exists(p->srcRoot)) { [fm removeItemAtPath:p->staged error:nil]; [fm createDirectoryAtPath:p->staged.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
        if (![fm moveItemAtPath:p->srcRoot toPath:p->staged error:&e]) { rc = ferr(e, why, wn); goto undo; } }
    if (exists(p->staged)) {
        if (ready && ready(why, wn)) { rc = 1; goto undo; }
        if (progress) progress(0.4);
        [fm createDirectoryAtPath:p->dstData.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
        if (exists(p->dstData) && ![fm moveItemAtPath:p->dstData toPath:[p->trash stringByAppendingPathComponent:@"data"] error:&e]) { rc = ferr(e, why, wn); goto undo; }
        FAIL_AT(1);
        if (![[NSData data] writeToFile:[p->trash stringByAppendingPathComponent:kNewData] options:0 error:&e]) { rc = ferr(e, why, wn); goto undo; }
        if (![fm moveItemAtPath:p->staged toPath:p->dstData error:&e]) { rc = ferr(e, why, wn); goto undo; }
        FAIL_AT(2);
        np++;
    }
    if (progress) progress(0.6);
    // ② 程序包：各版本目录挪进游戏库的 program/，最后换上 catalogue.json（放最后 = 之前任何一步失败都还是装之前的样子）
    if (exists(p->srcProg)) {
        [fm createDirectoryAtPath:p->dstProg withIntermediateDirectories:YES attributes:nil error:nil];
        NSString *jn = [p->trash stringByAppendingPathComponent:kNewProg];
        for (NSString *n in [fm contentsOfDirectoryAtPath:p->srcProg error:nil]) {
            if ([n isEqualToString:@"catalogue.json"]) continue;
            NSString *d = [p->dstProg stringByAppendingPathComponent:n];
            if (exists(d) && ![fm moveItemAtPath:d toPath:[p->trash stringByAppendingPathComponent:[@"prog-" stringByAppendingString:n]] error:&e]) { rc = ferr(e, why, wn); goto undo; }
            NSString *j = [([NSString stringWithContentsOfFile:jn encoding:NSUTF8StringEncoding error:nil] ?: @"") stringByAppendingFormat:@"%@\n", n];
            if (![j writeToFile:jn atomically:YES encoding:NSUTF8StringEncoding error:&e]) { rc = ferr(e, why, wn); goto undo; }
            if (![fm moveItemAtPath:[p->srcProg stringByAppendingPathComponent:n] toPath:d error:&e]) { rc = ferr(e, why, wn); goto undo; }
            FAIL_AT(3);
        }
        FAIL_AT(4);
        NSString *cs = [p->srcProg stringByAppendingPathComponent:@"catalogue.json"], *cd = [p->dstProg stringByAppendingPathComponent:@"catalogue.json"];
        if (exists(cs) && rename(cs.fileSystemRepresentation, cd.fileSystemRepresentation)) { snprintf(why, wn, "catalogue.json: %s", strerror(errno)); rc = 1; goto undo; }
        np++;
    }
#undef FAIL_AT
    if (progress) progress(0.9);
    [fm removeItemAtPath:p->trash error:nil];
    if (parts) *parts = np;
    return 0;
undo:
    if (s2a_opi_rollback(p, rw, sizeof rw) < 0) { size_t n = strlen(why); snprintf(why + n, wn - n, " (rollback: %s)", rw); }   // 工作目录留着，放弃前会再退一次
    return rc;
}

int s2a_opi_drop_uninstalled(const s2a_opi_paths *p, NSString *gameDocs, NSString *gid) {
    NSFileManager *fm = NSFileManager.defaultManager; int n = 0;
    if (!gid.length || exists([p->dstProg stringByAppendingPathComponent:@"catalogue.json"])) return 0;   // 装着这一款：种子与目录都是它的，留着
    NSMutableArray *chains = [NSMutableArray array];
    if (gameDocs.length) {
        NSString *w = [[gameDocs stringByAppendingPathComponent:@"wire"] stringByAppendingPathComponent:gid];
        [fm removeItemAtPath:[w stringByAppendingPathComponent:@"pso_cloud.tsv"] error:nil];   // 云端取的，可重取
        [chains addObject:@[w, w.stringByDeletingLastPathComponent, gameDocs]];
    }
    [chains addObject:@[p->dstProg, p->dstProg.stringByDeletingLastPathComponent]];
    [chains addObject:@[p->dstData, p->dstData.stringByDeletingLastPathComponent]];
    for (NSArray *c in chains)
        for (NSString *d in c) {
            if (!d.length || [fm contentsOfDirectoryAtPath:d error:nil].count || rmdir(d.fileSystemRepresentation)) break;   // 不空（或不在）就停：玩家别的东西不碰
            n++;
        }
    return n;
}
