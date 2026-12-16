// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 「缺提高内存上限」提示按签名来源选措辞（12-11）：近 7 天这条提示的诊断约 4 成日志写着「描述文件的 App ID 与包名不符」——
//   玩家用第三方签名工具 / 买的证书（通配或别人的描述文件）重签了 S2Arm，这类签名给不了这项权限，原提示里恰好没写这一路。
//   描述文件的 App ID 与「团队号.本包包名」对不上（s2a_prov_signing_ids_self 返回 1，ios/prov_expiry.m）时调用点改用 <键>.thirdParty（键照旧写成字面量，tests/ios_l10n_test.py ②）：首句直接点名、给出换哪种装法；
//   对得上 / 读不到描述文件（ad-hoc / TrollStore）照旧用通用措辞（通用正文里也补了第三方这一条）。
//   调用点：开局失败原因（app.m）、上次异常退出的诊断询问（diag.m）、游戏库顶提示条与游戏里的提示条（iml_probe.m）
#import <Foundation/Foundation.h>

int s2a_prov_signing_ids_self(char *team, size_t team_n, char *appid, size_t appid_n);   // ios/prov_expiry.m：1 = App ID 与包名不符
static int (*g_ids)(char *, size_t, char *, size_t) = s2a_prov_signing_ids_self;
void s2a_iml_text_test_prov(int (*f)(char *, size_t, char *, size_t)) { g_ids = f ? f : s2a_prov_signing_ids_self; }   // 单测换掉「读包里的描述文件」

// 1 = 第三方 / 通配描述文件重签
int s2a_iml_third_party(void) { char team[64] = "", appid[512] = ""; return g_ids(team, sizeof team, appid, sizeof appid) == 1; }

// 独立 App（一 App 一游戏：包里只有一款且程序在包里，runtime/src/launchctx.c s2a_launch_ctx_single_game，同自检页 s2a_selfcheck_app_body）（12-16 #3267 后续 D-QYV4 / D-KEWS）：
//   手机上没有 S2Arm，也就没有「续签 S2Arm」那一格，通用 / 第三方措辞里那条路玩家走不了。调用点改用 <键>.app（键照旧写字面量）：
//   说「这个 App 签名时没带」+ 自检页同一套下一步（证书发放人给这款的 App ID 开启 / 电脑上的 S2Arm 改用 Apple ID 签名再对这款点「推到 iPhone」）。
//   独立 App 先于第三方判：第三方那句点名的是「重签了 S2Arm」，独立 App 的正文已含证书发放人那一路
int s2a_launch_ctx_single_game(const char *bundle_dir, char *gid, size_t gid_n);   // runtime/src/launchctx.c（单测给替身）
const char *s2a_launch_ctx_bundle_dir(void);
int s2a_iml_app(void) { char g[17]; return s2a_launch_ctx_single_game(s2a_launch_ctx_bundle_dir(), g, sizeof g) != 0; }

