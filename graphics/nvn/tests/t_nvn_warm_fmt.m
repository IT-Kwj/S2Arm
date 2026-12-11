// 预热清单行的附件格式核对（D-HA7S：0400486024DEC000 iPhone 多局开局即中止。随包种子里一份外部公开清单的 R 行，颜色附件 0 = Depth32Float、深度 0；
//   预热线程照它建管线，Metal 不返回错误、直接断言「颜色附件 0 不能是深度格式」中止进程）。
// 期望按 MTLPixelFormat 原值手写，不由被测实现推出（BGRA8Unorm 80、Depth32Float 252、Stencil8 253、Depth32Float_Stencil8 260）：
//   ① pso_key_fmt_bad：颜色 0 = 80 深度 252 → 合法；颜色 0 = 252 → 不合法；颜色 3 = 253 → 不合法；深度 = 80 → 不合法；模板 = 252 → 不合法；
//      深度 260 + 模板 260、颜色全空 → 合法
//   ② warm_parse 一份清单：R(颜色 0 = 252) + R(颜色 0 = 80、深度 252) + M(颜色 0 = 252) → 渲染任务 1 个（合法那行），网格任务 0 个，丢掉计数 2
// 反证（修前）：同一单测编改前的 nvn_mtl.m → ② 渲染任务 2 个（坏行照建，设备上即中止）
#include "nvn_mtl_view.h"   // nvn_mtl.m 的声明视图（tools/nvn_mtl_view.py）：nvn_mtl.m 编一次、各单测共用，链 $(NVN_MTL_VIEW_LIB)

static unsigned checks, fails;
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "FAIL setup %s:%d %s\n", __FILE__, __LINE__, #x); exit(2); } } while (0)
#define VERIFY(c, ...) do { checks++; int ok_ = !!(c); if (!ok_) fails++; printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)

static pso_key fk(uint32_t c0, uint32_t c3, uint32_t d, uint32_t s) { pso_key k; memset(&k, 0, sizeof k); k.cfmt[0] = c0; k.cfmt[3] = c3; k.dfmt = d; k.sfmt = s; return k; }

int main(void) { @autoreleasepool {
    setvbuf(stdout, NULL, _IOLBF, 0);
    pso_key a = fk(80, 0, 252, 0), b = fk(252, 0, 0, 0), c = fk(80, 253, 0, 0), d = fk(80, 0, 80, 0), e = fk(80, 0, 0, 252), f = fk(0, 0, 260, 260);
    VERIFY(!pso_key_fmt_bad(&a) && pso_key_fmt_bad(&b) && pso_key_fmt_bad(&c) && pso_key_fmt_bad(&d) && pso_key_fmt_bad(&e) && !pso_key_fmt_bad(&f),
           "① 合法 / 不合法：80+252 %s，颜色 252 %s，颜色 3 = 253 %s，深度 80 %s，模板 252 %s，260+260 %s（期望 合法 / 不 / 不 / 不 / 不 / 合法）",
           pso_key_fmt_bad(&a) ? "不" : "合法", pso_key_fmt_bad(&b) ? "不" : "合法", pso_key_fmt_bad(&c) ? "不" : "合法",
           pso_key_fmt_bad(&d) ? "不" : "合法", pso_key_fmt_bad(&e) ? "不" : "合法", pso_key_fmt_bad(&f) ? "不" : "合法");
    mtl_init();
    NSString *K = @"53bfc39140bd79b5", *F = @"0123456789abcdef";
    g_shmap = [NSMutableDictionary dictionaryWithDictionary:@{ K: @"vertex", F: @"pixel" }];
    char hb[sizeof(pso_skey) * 2 + 1], hg[sizeof(pso_skey) * 2 + 1];
    pso_skey sk; memset(&sk, 0, sizeof sk); snprintf(sk.vs, sizeof sk.vs, "%s_b", K.UTF8String); snprintf(sk.fs, sizeof sk.fs, "%s_b", F.UTF8String);
    sk.k = b; pso_skey_hex(&sk, hb); sk.k = a; pso_skey_hex(&sk, hg);
    NSString *list = [NSString stringWithFormat:@"# seed\nR\t%s\nR\t%s\nM\t%s\t-\t0\n", hb, hg, hb];
    NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"t_nvn_warm_fmt_%d.tsv", getpid()]];
    REQUIRE([list writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:nil]);
    long lines = 0; NSArray<WarmTask *> *tasks = warm_parse(@[path], &lines);
    int nr = 0, nm = 0; for (WarmTask *t in tasks) { if (t->kind == 1) nr++; else if (t->kind == 4) nm++; }
    VERIFY(nr == 1 && nm == 0 && g_warm_fmt_bad == 2, "② 清单 R(坏) + R(好) + M(坏) → 渲染任务 %d、网格任务 %d、丢掉 %llu（期望 1 / 0 / 2）", nr, nm, (unsigned long long)g_warm_fmt_bad);
    [NSFileManager.defaultManager removeItemAtPath:path error:nil];
    printf("%s t_nvn_warm_fmt：%u 项，%u 项失败（预热丢掉 Metal 会当场中止的附件格式行）\n", fails ? "✗" : "✓", checks, fails);
    return fails != 0;
} }
