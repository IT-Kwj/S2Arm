// iml_text.m 单测：「缺提高内存上限」提示按签名来源选措辞。合成「CMS 头 + XML plist + CMS 尾」的描述文件，经真解析（ios/prov_expiry.m s2a_prov_signing_ids）
//   判「第三方 / 通配描述文件重签」。期望按描述文件写法与本包包名手算（不跑被测判定）：
//   ① App ID = 团队号.本包包名（电脑上的 S2Arm / AltStore 自己的 Apple ID 签）→ 通用措辞（0）
//   ② App ID = 团队号.别的包名（第三方签名工具 / 买的证书：卖家的描述文件，包名对不上）→ 第三方措辞（1）
//   ③ App ID = 团队号.*（通配，付费团队自己签也会这样）→ 通用措辞（0；通用正文里有第三方那一条）
//   ④ 读不到描述文件（ad-hoc / TrollStore）→ 通用措辞（0）
//   ⑤⑥ 独立 App（12-16）：启动上下文（替身，期望手写）判包里只有一款 → s2a_iml_app 1，多款容器 → 0；问的是 App 包根那个目录
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <string.h>
int s2a_prov_signing_ids(const char *prov_path, const char *bundle_id, char *team, size_t team_n, char *appid, size_t appid_n);
void s2a_iml_text_test_prov(int (*f)(char *, size_t, char *, size_t));
int s2a_iml_third_party(void);
int s2a_iml_app(void);
// 启动上下文替身（runtime/src/launchctx.c 的两个函数）：g_single = 这次包里是不是只有一款；记下被问的目录
static int g_single; static char g_asked[64];
const char *s2a_launch_ctx_bundle_dir(void) { return "/fake/App.app"; }
int s2a_launch_ctx_single_game(const char *b, char *gid, size_t n) { snprintf(g_asked, sizeof g_asked, "%s", b ? b : ""); if (g_single && n) snprintf(gid, n, "0100000000010000"); return g_single; }
static int bad;
static void ck(int ok, const char *what) { printf("%s %s\n", ok ? "  ok" : "  ✗", what); if (!ok) bad++; }
static NSString *g_path;
static int ids_from_file(char *team, size_t tn, char *appid, size_t an) { return s2a_prov_signing_ids(g_path.UTF8String, "io.s2arm.games.example", team, tn, appid, an); }
static void use(NSString *name, NSString *appid) {
    g_path = [NSTemporaryDirectory() stringByAppendingPathComponent:name];
    NSMutableData *d = [NSMutableData data];
    const uint8_t head[] = {0x30, 0x82, 0x1f, 0x3c, 0x06, 0x09, 0x2a, 0x86, 0x48, 0x00, 0xff}, tail[] = {0xa0, 0x82, 0x0d, 0x00, 0x30, 0x3c};
    [d appendBytes:head length:sizeof head];
    if (appid) {
        NSString *pl = [NSString stringWithFormat:@"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>TeamIdentifier</key><array><string>ABCDE12345</string></array>"
                        "<key>Entitlements</key><dict><key>application-identifier</key><string>%@</string></dict></dict></plist>", appid];
        [d appendData:[pl dataUsingEncoding:NSUTF8StringEncoding]];
    }
    [d appendBytes:tail length:sizeof tail]; [d writeToFile:g_path atomically:YES];
}
int main(void) { @autoreleasepool {
    s2a_iml_text_test_prov(ids_from_file);
    use(@"t_iml_exact.mobileprovision", @"ABCDE12345.io.s2arm.games.example");
    ck(s2a_iml_third_party() == 0, "① App ID = 团队号.本包包名 → 通用措辞");
    use(@"t_iml_other.mobileprovision", @"ABCDE12345.com.seller.signtool");
    ck(s2a_iml_third_party() == 1, "② App ID = 团队号.别的包名（第三方 / 买的证书）→ 第三方措辞");
    use(@"t_iml_wild.mobileprovision", @"ABCDE12345.*");
    ck(s2a_iml_third_party() == 0, "③ 通配 App ID → 通用措辞");
    use(@"t_iml_none.mobileprovision", nil);
    ck(s2a_iml_third_party() == 0, "④ 读不到描述文件 → 通用措辞");
    s2a_iml_text_test_prov(NULL);
    g_single = 1; ck(s2a_iml_app() == 1 && !strcmp(g_asked, "/fake/App.app"), "⑤ 独立 App（包里只有一款，问的是 App 包根）→ .app 措辞");
    g_single = 0; ck(s2a_iml_app() == 0, "⑥ 多款容器 → 不用 .app 措辞");
    if (bad) { printf("✗ t_iml_text：%d 项不通\n", bad); return 1; }
    printf("✓ t_iml_text 单测全过\n"); return 0;
}}
