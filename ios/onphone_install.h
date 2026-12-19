// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 手机出包装库段的文件搬动（ios/onphone_pack.m 段 11 调）：只依赖 Foundation，Mac 上可单测（tests/onphone_install_test.sh）。
//   装 = 资源包换进游戏库（旧的进工作目录 trash/data）→ 各程序版本目录换进 program/（旧的进 trash/prog-<名>，新挪进的名字记进 trash/new-prog.txt）
//     → 最后换上 catalogue.json（游戏库按它认这一款）。换上 catalogue.json 之前任何时刻停下（失败 / App 被杀），都能按 trash 原样退回装之前。
//   退回（s2a_opi_rollback）：装库失败当场调；续跑重进装库段先调（上次被杀在半路）；玩家放弃 / 取消、删工作目录前调——
//     否则旧资源包跟着工作目录一起被删，玩家原本能玩的这一款就没了。
#pragma once
#import <Foundation/Foundation.h>

typedef struct {
    NSString *srcRoot;   // <job>/out/root：出好的资源包根（装库段先挪成 staged）
    NSString *staged;    // <job>/lib/<号>/资源包：待换进游戏库的资源包
    NSString *srcProg;   // <job>/lib/<号>/program：待换进游戏库的程序包（含 catalogue.json）
    NSString *dstData;   // 游戏库里这一款的资源包根
    NSString *dstProg;   // 游戏库里这一款的 program/
    NSString *trash;     // <job>/trash：换下来的旧件
} s2a_opi_paths;

// 资源包已挪到 staged、换进游戏库之前调（写清单）；返回非 0 = 失败，why 已填
typedef int (^s2a_opi_ready_fn)(char *why, size_t wn);
typedef void (^s2a_opi_progress_fn)(double f);

// 装：0 装好（trash 已删）；1 失败（已退回装之前，why 已填）。parts = 装进去的包数（资源包 / 程序包）。
//   fail_at：只给单测——在第 N 个搬动点之后假装失败（1 旧资源包进 trash 后，2 新资源包进库后，3 第一个程序目录换进后，4 换 catalogue.json 前）；生产传 0
int s2a_opi_install(const s2a_opi_paths *p, s2a_opi_ready_fn ready, s2a_opi_progress_fn progress, int fail_at, long *parts, char *why, size_t wn);
// 退回装之前：1 = 有换下的旧件、已退回；0 = 没东西要退（没开始装，或 catalogue.json 已换上 = 已装好，只清 trash）；-1 = 退回时有一步没做成（why 已填）
int s2a_opi_rollback(const s2a_opi_paths *p, char *why, size_t wn);
// 放弃一单后（先 s2a_opi_rollback）回收这一款没装进游戏库时出包提前建的东西：dstProg 下没有 catalogue.json 时，删云端种子 wire/<号>/pso_cloud.tsv，
//   再自下而上删空目录（gameDocs 的 wire/<号>、wire、gameDocs 本身；dstProg 与其上一级；dstData 与其上一级），不空就停：玩家别的东西不碰。返回删掉的目录数
int s2a_opi_drop_uninstalled(const s2a_opi_paths *p, NSString *gameDocs, NSString *gid);
