// 管线归档身份要设备（pso_archive.h par_open_dir）：0.6.10 iOS 快照恢复局在 mtl_init 之前就建着色器、起预热，开归档时 g_dev 还是空，
//   身份里 GPU 名写成「?」→ 和存着的不符整档删掉、再写「?」，下一局设备在时又判「变了」再删，恢复局与其后普通局交替清空、每次全部重编。
//   直接包含生产 nvn_mtl.m，归档目录放临时目录（g_par_harvest 指过去），里面先放「这台设备的身份 + 一个归档文件 k1」。期望（手写，不跑被测逻辑推）：
//   ① 设备没建好时开归档：k1 文件还在、identity.json 字节不变、归档不算打开（g_par_on 0）
//   ② 同一进程设备建好后再开：k1 还在、身份不变、归档打开且认得 k1
//   ③ 下一次起局（另起子进程，一开始就有设备）：k1 还在、认得 k1——连续两次起局归档被复用
//   ④ 手机上存着旧版本写的「gpu: ?」戳（12-02 玩家诊断 7 次因此整档删）：另起子进程开归档 → k1 还在、认得 k1、戳里 GPU 改写成本机名字
//   ⑤ 随包管线按系统大版本分目录（par_bundle_dir）：有 pipelines.ios27 → iOS 27 用它；iOS 26 没有自己那份 → 用 pipelines/（老包形态）；
//     只有单个 pipelines/ 的老包 → iOS 27 也用它；pipelines.ios27 是文件不是目录 → 不认
#include "nvn_mtl_view.h"   // nvn_mtl.m 的声明视图（tools/nvn_mtl_view.py）：nvn_mtl.m 编一次、各单测共用，链 $(NVN_MTL_VIEW_LIB)
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
static unsigned checks, failures;
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "FAIL setup %s:%d: %s\n", __FILE__, __LINE__, #c); exit(2); } } while (0)
#define VERIFY(c, ...) do { checks++; int ok_ = !!(c); if (!ok_) failures++; printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)

static NSString *read_text(NSString *dir, NSString *name) { return [NSString stringWithContentsOfFile:[dir stringByAppendingPathComponent:name] encoding:NSUTF8StringEncoding error:nil]; }
static BOOL has(NSString *dir, NSString *name) { return [NSFileManager.defaultManager fileExistsAtPath:[dir stringByAppendingPathComponent:name]]; }

int main(int argc, char **argv) { @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice(); REQUIRE(dev);
    if (argc == 3 && !strcmp(argv[1], "--old-stamp")) {   // ④ 子进程：存着的戳 GPU 是「?」
        g_dev = dev; g_par_harvest = argv[2]; par_open_dir();
        NSString *dir = @(argv[2]);
        NSDictionary *st = [NSJSONSerialization JSONObjectWithData:[NSData dataWithContentsOfFile:[dir stringByAppendingPathComponent:@"identity.json"]] options:0 error:nil];
        return has(dir, @"k1.metalarchive") && g_par_on && [g_par_have containsObject:@"k1"] && [st[@"gpu"] isEqual:dev.name] ? 0 : 1;
    }
    if (argc == 3 && !strcmp(argv[1], "--next-run")) {   // ③ 子进程：下一次起局，一开始就有设备
        g_dev = dev; g_par_harvest = argv[2]; par_open_dir();
        NSString *dir = @(argv[2]);
        return has(dir, @"k1.metalarchive") && g_par_on && [g_par_have containsObject:@"k1"] ? 0 : 1;
    }
    char tmpl[] = "/tmp/t_pso_identity.XXXXXX"; REQUIRE(mkdtemp(tmpl));
    NSString *dir = @(tmpl);
    NSString *want = [[NSString alloc] initWithData:[NSJSONSerialization dataWithJSONObject:par_identity(dev) options:NSJSONWritingSortedKeys error:nil] encoding:NSUTF8StringEncoding];
    REQUIRE([want writeToFile:[dir stringByAppendingPathComponent:@"identity.json"] atomically:YES encoding:NSUTF8StringEncoding error:nil]);
    REQUIRE([[NSData dataWithBytes:"k1" length:2] writeToFile:[dir stringByAppendingPathComponent:@"k1.metalarchive"] atomically:YES]);
    g_par_harvest = tmpl;

    g_dev = nil; par_open_dir();
    VERIFY(has(dir, @"k1.metalarchive") && [read_text(dir, @"identity.json") isEqualToString:want] && !g_par_on,
           "① 设备没建好时开归档：期望 k1 在、身份不变、未打开 → 真结果 k1 %s、身份 %s、打开 %d",
           has(dir, @"k1.metalarchive") ? "在" : "被删", [read_text(dir, @"identity.json") isEqualToString:want] ? "不变" : (read_text(dir, @"identity.json") ?: @"(没有)").UTF8String, g_par_on);

    g_dev = dev; par_open_dir();
    VERIFY(has(dir, @"k1.metalarchive") && [read_text(dir, @"identity.json") isEqualToString:want] && g_par_on && [g_par_have containsObject:@"k1"],
           "② 设备建好后再开：期望 k1 在、身份不变、打开且认得 k1 → 真结果 k1 %s、身份 %s、打开 %d、认得 %d",
           has(dir, @"k1.metalarchive") ? "在" : "被删", [read_text(dir, @"identity.json") isEqualToString:want] ? "不变" : "变了", g_par_on, (int)[g_par_have containsObject:@"k1"]);

    pid_t pid; char *cargv[] = {argv[0], "--next-run", tmpl, NULL}; int st = -1;
    REQUIRE(posix_spawn(&pid, argv[0], NULL, NULL, cargv, environ) == 0); REQUIRE(waitpid(pid, &st, 0) == pid);
    VERIFY(WIFEXITED(st) && WEXITSTATUS(st) == 0, "③ 下一次起局（子进程，有设备）：期望 归档被复用（k1 在且认得）→ 真结果 子进程退出 %d", WIFEXITED(st) ? WEXITSTATUS(st) : -1);

    char tmpl2[] = "/tmp/t_pso_identity_old.XXXXXX"; REQUIRE(mkdtemp(tmpl2));
    NSString *dir2 = @(tmpl2);
    NSMutableDictionary *old = [par_identity(dev) mutableCopy]; old[@"gpu"] = @"?";
    REQUIRE([[NSJSONSerialization dataWithJSONObject:old options:NSJSONWritingSortedKeys error:nil] writeToFile:[dir2 stringByAppendingPathComponent:@"identity.json"] atomically:YES]);
    REQUIRE([[NSData dataWithBytes:"k1" length:2] writeToFile:[dir2 stringByAppendingPathComponent:@"k1.metalarchive"] atomically:YES]);
    char *cargv2[] = {argv[0], "--old-stamp", tmpl2, NULL}; st = -1;
    REQUIRE(posix_spawn(&pid, argv[0], NULL, NULL, cargv2, environ) == 0); REQUIRE(waitpid(pid, &st, 0) == pid);
    VERIFY(WIFEXITED(st) && WEXITSTATUS(st) == 0, "④ 存着旧版本的「gpu: ?」戳：期望 k1 在、认得 k1、戳改成本机 GPU 名 → 真结果 子进程退出 %d", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    [NSFileManager.defaultManager removeItemAtPath:dir2 error:nil];

    char tmpl3[] = "/tmp/t_pso_bundle.XXXXXX"; REQUIRE(mkdtemp(tmpl3));
    NSString *b = @(tmpl3), *fm_ios27 = [b stringByAppendingPathComponent:@"pipelines.ios27"], *plain = [b stringByAppendingPathComponent:@"pipelines"];
    REQUIRE([NSFileManager.defaultManager createDirectoryAtPath:plain withIntermediateDirectories:YES attributes:nil error:nil]);
    VERIFY([par_bundle_dir(b, @"ios", 27) isEqualToString:plain], "⑤a 老包只有 pipelines/：期望 iOS 27 用 pipelines → 真结果 %s", par_bundle_dir(b, @"ios", 27).lastPathComponent.UTF8String);
    REQUIRE([@"x" writeToFile:fm_ios27 atomically:YES encoding:NSUTF8StringEncoding error:nil]);
    VERIFY([par_bundle_dir(b, @"ios", 27) isEqualToString:plain], "⑤b pipelines.ios27 是文件：期望 不认、用 pipelines → 真结果 %s", par_bundle_dir(b, @"ios", 27).lastPathComponent.UTF8String);
    REQUIRE([NSFileManager.defaultManager removeItemAtPath:fm_ios27 error:nil]);
    REQUIRE([NSFileManager.defaultManager createDirectoryAtPath:fm_ios27 withIntermediateDirectories:YES attributes:nil error:nil]);
    VERIFY([par_bundle_dir(b, @"ios", 27) isEqualToString:fm_ios27], "⑤c 有 pipelines.ios27：期望 iOS 27 用它 → 真结果 %s", par_bundle_dir(b, @"ios", 27).lastPathComponent.UTF8String);
    VERIFY([par_bundle_dir(b, @"ios", 26) isEqualToString:plain], "⑤d iOS 26 没有自己那份：期望 用 pipelines → 真结果 %s", par_bundle_dir(b, @"ios", 26).lastPathComponent.UTF8String);
    VERIFY([par_bundle_dir(b, @"macos", 27) isEqualToString:plain], "⑤e macOS 27 不拿 iOS 那份：期望 用 pipelines → 真结果 %s", par_bundle_dir(b, @"macos", 27).lastPathComponent.UTF8String);
    [NSFileManager.defaultManager removeItemAtPath:b error:nil];

    [NSFileManager.defaultManager removeItemAtPath:dir error:nil];
    printf("%s t_nvn_pso_identity：%u 项，%u 项不符\n", failures ? "✗" : "✓", checks, failures);
    return failures ? 1 : 0;
} }
