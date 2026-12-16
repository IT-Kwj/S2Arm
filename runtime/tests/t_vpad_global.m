// 全部游戏共用的默认布局（#3252，ios/vpad_layout.m S2AVPadLayoutStore 跟随 / 分叉）。跑：make native-test-vpad_global
// 目录：App 级 A = <root>/VPadLayouts，全局默认 = A/global，游戏 g* = <root>/games/g*/VPadLayouts。期望值手算：
//   ① 新游戏 gA（目录里什么都没有）：跟随；global 空 → 选中 default
//   ② 升级上来的 gB（目录里已有 .selection.json = 2d）：不跟随、记下 .own、选中 2d
//   ③ gA 跟随中选 touch：先分叉 → gA/.own 在、gA 选中 touch、global 里没有 .selection.json（没改到默认）
//   ④ gB 设为全部游戏的默认：global/.selection.json 的 id = 2d；gB 改为跟随；gB 自己那份在 gB/.own_backup/.selection.json
//   ⑤ 新游戏 gC：跟随 → 选中 2d（读 global）
//   ⑥ 单独改过的 gA 照旧：仍是 touch
//   ⑦ gA 恢复默认：跟随、选中 2d；gA/.own_backup/.selection.json 的 id = touch
//   ⑧ 编辑取消（整体还原外观）不分叉：gD 跟随中 restoreKeyStyleSnapshot(原样) → 仍跟随、gD/.own 不在
//   ⑨ 分屏存储跟随中经共用存储写（ZL/ZR 锁定）：一起换到本款 → 分屏 directory = games/gE/VPadLayouts/split，gE/.hold_lock.json 在、global 没有
//   ⑩ 单款壳（布局目录 = App 级目录）：canFollowGlobal = NO
//   ⑪ gB 设默认前记过「手动选过」：global 里没有 .manual，跟随的 gC 不算手动选过（游戏声明触屏时的自动切照常）
#import <Foundation/Foundation.h>
#import "../../ios/vpad_layout.h"
static int bad;
#define CK(c, ...) do { if (c) printf("✓ "); else { printf("✗ "); bad++; } printf(__VA_ARGS__); printf("\n"); } while (0)
static NSString *root;
static NSURL *app(void) { return [NSURL fileURLWithPath:[root stringByAppendingPathComponent:@"VPadLayouts"] isDirectory:YES]; }
static NSURL *game(NSString *g) { return [NSURL fileURLWithPath:[root stringByAppendingPathComponent:[NSString stringWithFormat:@"games/%@/VPadLayouts", g]] isDirectory:YES]; }
static S2AVPadLayoutStore *store(NSString *g) { return [[S2AVPadLayoutStore alloc] initWithDirectory:game(g) settingsDirectory:app() split:NO]; }
static BOOL has(NSURL *dir, NSString *name) { return [NSFileManager.defaultManager fileExistsAtPath:[dir URLByAppendingPathComponent:name].path]; }
static NSString *selId(NSURL *dir) {
    NSData *d = [NSData dataWithContentsOfURL:[dir URLByAppendingPathComponent:@".selection.json"]];
    return d ? [NSJSONSerialization JSONObjectWithData:d options:0 error:nil][@"id"] : nil;
}
int main(void) {
    @autoreleasepool {
        root = [NSTemporaryDirectory() stringByAppendingPathComponent:[@"vpad_global_" stringByAppendingString:NSUUID.UUID.UUIDString]];
        NSFileManager *fm = NSFileManager.defaultManager; NSURL *global = [app() URLByAppendingPathComponent:@"global" isDirectory:YES];
        NSError *e;

        S2AVPadLayoutStore *a = store(@"gA");
        CK(a.canFollowGlobal && a.followsGlobal && [a.selectedIdentifier isEqualToString:@"default"], "① 新游戏 gA 跟随、选中 %s", a.selectedIdentifier.UTF8String);

        [fm createDirectoryAtURL:game(@"gB") withIntermediateDirectories:YES attributes:nil error:nil];
        [[@"{\"schemaVersion\":1,\"id\":\"2d\"}" dataUsingEncoding:NSUTF8StringEncoding] writeToURL:[game(@"gB") URLByAppendingPathComponent:@".selection.json"] atomically:YES];
        S2AVPadLayoutStore *b = store(@"gB");
        CK(!b.followsGlobal && has(game(@"gB"), @".own") && [b.selectedIdentifier isEqualToString:@"2d"], "② 升级上来的 gB：不跟随、.own 在、选中 %s", b.selectedIdentifier.UTF8String);

        BOOL ok = [a selectIdentifier:@"touch" error:&e];
        CK(ok && !a.followsGlobal && has(game(@"gA"), @".own") && [selId(game(@"gA")) isEqualToString:@"touch"] && !has(global, @".selection.json"),
           "③ gA 跟随中选 touch：分叉到本款（选中 %s），默认没被改（global 选择记录 %s）", selId(game(@"gA")).UTF8String, has(global, @".selection.json") ? "在" : "不在");

        CK([b markManual:&e] && has(game(@"gB"), @".manual"), "④前 gB 记下手动选过");
        ok = [b makeGlobalDefault:&e];
        CK(ok && [selId(global) isEqualToString:@"2d"] && b.followsGlobal && [selId([game(@"gB") URLByAppendingPathComponent:@".own_backup"]) isEqualToString:@"2d"],
           "④ gB 设为默认：global 选 %s、gB 跟随 %d、备份 %s", selId(global).UTF8String, b.followsGlobal, selId([game(@"gB") URLByAppendingPathComponent:@".own_backup"]).UTF8String);

        S2AVPadLayoutStore *c = store(@"gC");
        CK(c.followsGlobal && [c.selectedIdentifier isEqualToString:@"2d"], "⑤ 新游戏 gC 跟随默认：选中 %s", c.selectedIdentifier.UTF8String);
        CK(!has(global, @".manual") && !c.manualChosen, "⑪ 手动标记不进默认：global/.manual %s、gC 手动 %d（游戏声明触屏时仍能自动切）", has(global, @".manual") ? "在" : "不在", c.manualChosen);

        a = store(@"gA");
        CK(!a.followsGlobal && [a.selectedIdentifier isEqualToString:@"touch"], "⑥ 单独改过的 gA 照旧：选中 %s", a.selectedIdentifier.UTF8String);

        ok = [a followGlobal:&e]; a = store(@"gA");
        CK(ok && a.followsGlobal && [a.selectedIdentifier isEqualToString:@"2d"] && [selId([game(@"gA") URLByAppendingPathComponent:@".own_backup"]) isEqualToString:@"touch"],
           "⑦ gA 恢复默认：跟随、选中 %s、备份 %s", a.selectedIdentifier.UTF8String, selId([game(@"gA") URLByAppendingPathComponent:@".own_backup"]).UTF8String);

        S2AVPadLayoutStore *d = store(@"gD");
        ok = [d restoreKeyStyleSnapshot:[d keyStyleSnapshot] error:&e];
        CK(ok && d.followsGlobal && !has(game(@"gD"), @".own"), "⑧ 编辑取消不分叉：gD 跟随 %d、.own %s", d.followsGlobal, has(game(@"gD"), @".own") ? "在" : "不在");

        S2AVPadLayoutStore *sp = [[S2AVPadLayoutStore alloc] initWithDirectory:game(@"gE") settingsDirectory:app() split:YES];
        ok = [sp setHoldLockEnabled:NO error:&e];
        NSString *want = [game(@"gE") URLByAppendingPathComponent:@"split"].URLByStandardizingPath.path;
        CK(ok && !sp.followsGlobal && [sp.directory.URLByStandardizingPath.path isEqualToString:want] && has(game(@"gE"), @".hold_lock.json") && !has(global, @".hold_lock.json"),
           "⑨ 分屏经共用存储写：一起换到本款（directory %s）", sp.directory.path.UTF8String);

        S2AVPadLayoutStore *one = [[S2AVPadLayoutStore alloc] initWithDirectory:app() settingsDirectory:app() split:NO];
        CK(!one.canFollowGlobal && !one.followsGlobal, "⑩ 单款壳：没有全局默认");

        [fm removeItemAtPath:root error:nil];
    }
    if (bad) printf("✗ t_vpad_global：%d 项不通\n", bad); else printf("✓ t_vpad_global：全部通过\n");
    return bad ? 1 : 0;
}
