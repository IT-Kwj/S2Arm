#!/bin/bash
# 手机出包装库段（ios/onphone_install.m）单测：在 Mac 上编同一份源，在临时目录里摆出「游戏库里已装着旧版」+「工作目录里出好的新版」，
#   在每个搬动点假装失败（fail_at 1–4），核：失败后游戏库逐字节还是旧版（catalogue.json、资源包、程序目录）、新版回到工作目录可续跑；
#   再模拟「装到一半 App 被杀」（不走失败退回）→ 玩家放弃（s2a_opi_rollback + 删工作目录）→ 旧版完整、游戏库能认（catalogue.json 指的目录在）；
#   第一次装（库里没有旧版）半路失败 → 放弃 → 游戏库不留新资源包、空目录与云端种子回收；装好后再调退回不动已装好的。期望值直接写在下面，不跑被测实现推算。
[ "$(uname -s)" = Darwin ] && command -v xcrun > /dev/null || { echo "onphone_install：要 macOS + Xcode，本机 $(uname -s) 没跑（环境未就绪）"; exit 75; }
set -u
H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cat > "$T/main.m" <<'M'
#import <Foundation/Foundation.h>
#include "onphone_install.h"
static s2a_opi_paths P(NSString *r) {
    s2a_opi_paths p = { [r stringByAppendingPathComponent:@"job/out/root"], [r stringByAppendingPathComponent:@"job/lib/G/资源包"], [r stringByAppendingPathComponent:@"job/lib/G/program"],
                        [r stringByAppendingPathComponent:@"lib/G/资源包"], [r stringByAppendingPathComponent:@"lib/G/program"], [r stringByAppendingPathComponent:@"job/trash"] };
    return p;
}
// 用法：install <根> <fail_at> ｜ rollback <根> ｜ drop <根> <gameDocs>；打印返回值，why 进 stderr
int main(int argc, char **argv) { @autoreleasepool {
    NSString *op = @(argv[1]); s2a_opi_paths p = P(@(argv[2])); char why[1024] = ""; long parts = -1; int r;
    if ([op isEqualToString:@"install"]) r = s2a_opi_install(&p, ^int(char *w, size_t n) { (void)w; (void)n; return 0; }, nil, atoi(argv[3]), &parts, why, sizeof why);
    else if ([op isEqualToString:@"rollback"]) r = s2a_opi_rollback(&p, why, sizeof why);
    else r = s2a_opi_drop_uninstalled(&p, @(argv[3]), @"0100000000001000");
    printf("%d %ld\n", r, parts); if (why[0]) fprintf(stderr, "why: %s\n", why);
    return 0;
} }
M
clang -fobjc-arc -O1 -Wall -Werror -I"$H/ios" -o "$T/t" "$T/main.m" "$H/ios/onphone_install.m" -framework Foundation || { echo "✗ 编不过"; exit 1; }
ok=0; bad=0
ck() { if [ "$2" = "$3" ]; then echo "✓ $1：$2"; ok=$((ok + 1)); else echo "✗ $1：期望 $2 → 真结果 $3"; bad=$((bad + 1)); fi; }
lib_old() {   # 游戏库里装着旧版：资源包 2 个文件 + 程序目录 v-old + catalogue.json 指 v-old
    mkdir -p "$1/lib/G/资源包/sub" "$1/lib/G/program/v-old"
    printf 'old-a' > "$1/lib/G/资源包/a.bin"; printf 'old-b' > "$1/lib/G/资源包/sub/b.bin"
    printf 'old-main' > "$1/lib/G/program/v-old/main"; printf '{"dir":"v-old"}' > "$1/lib/G/program/catalogue.json"
}
job_new() {   # 工作目录里出好的新版：资源包产物根 + 程序目录 v-new + catalogue.json 指 v-new
    mkdir -p "$1/job/out/root" "$1/job/lib/G/program/v-new"
    printf 'new-a' > "$1/job/out/root/a.bin"; printf 'new-main' > "$1/job/lib/G/program/v-new/main"; printf '{"dir":"v-new"}' > "$1/job/lib/G/program/catalogue.json"
}
old_ok() {   # 游戏库逐字节是旧版、能认（catalogue.json 指的目录在）、没混进新版
    local r=$1
    [ "$(cat "$r/lib/G/资源包/a.bin" 2>/dev/null)$(cat "$r/lib/G/资源包/sub/b.bin" 2>/dev/null)" = old-aold-b ] || { echo 资源包不是旧版; return; }
    [ "$(cat "$r/lib/G/program/catalogue.json" 2>/dev/null)" = '{"dir":"v-old"}' ] || { echo catalogue.json 不是旧版; return; }
    [ "$(cat "$r/lib/G/program/v-old/main" 2>/dev/null)" = old-main ] || { echo 旧程序目录不在; return; }
    [ ! -e "$r/lib/G/program/v-new" ] || { echo 混进了新程序目录; return; }
    echo 旧版完整
}
# ① 每个搬动点失败：游戏库是旧版；新版留在工作目录，重跑装库能装好
for f in 1 2 3 4; do
    R="$T/f$f"; lib_old "$R"; job_new "$R"
    ck "搬动点 $f 失败：返回失败" "1 -1" "$("$T/t" install "$R" $f 2>/dev/null)"
    ck "搬动点 $f 失败：游戏库" 旧版完整 "$(old_ok "$R")"
    ck "搬动点 $f 失败：重跑装库装好 2 个包" "0 2" "$("$T/t" install "$R" 0 2>/dev/null)"
    ck "搬动点 $f 失败：重跑后是新版" 'new-a{"dir":"v-new"}new-main' "$(cat "$R/lib/G/资源包/a.bin")$(cat "$R/lib/G/program/catalogue.json")$(cat "$R/lib/G/program/v-new/main")"
    ck "搬动点 $f 失败：重跑后 trash 已清" 无 "$([ -e "$R/job/trash" ] && echo 有 || echo 无)"
done
# ② 装到一半被杀（造出搬动点 3 之后的现场：旧资源包、旧 v-old 已进 trash，新资源包、v-new 已进库，catalogue.json 还没换）→ 放弃
R="$T/kill"; lib_old "$R"; job_new "$R"
mkdir -p "$R/job/trash" "$R/job/lib/G"
mv "$R/lib/G/资源包" "$R/job/trash/data"; : > "$R/job/trash/new-data"; mv "$R/job/out/root" "$R/lib/G/资源包"
mv "$R/lib/G/program/v-old" "$R/job/trash/prog-v-old" 2>/dev/null; printf 'v-new\n' > "$R/job/trash/new-prog.txt"; mv "$R/job/lib/G/program/v-new" "$R/lib/G/program/v-new"
rm -rf "$R/lib/G/program/v-old"; mkdir -p "$R/job/trash/prog-v-old"; printf 'old-main' > "$R/job/trash/prog-v-old/main"
ck "被杀后放弃：退回返回 1（有旧件放回）" "1 -1" "$("$T/t" rollback "$R" 2>/dev/null)"
rm -rf "$R/job"
ck "被杀后放弃：游戏库" 旧版完整 "$(old_ok "$R")"
# ③ 第一次装（库里没有旧版）在搬动点 3 失败 → 放弃 → 游戏库不留新资源包，空目录与种子回收
R="$T/first"; job_new "$R"; mkdir -p "$R/docs/wire/0100000000001000"; printf 'seed' > "$R/docs/wire/0100000000001000/pso_cloud.tsv"
ck "第一次装失败：返回失败" "1 -1" "$("$T/t" install "$R" 3 2>/dev/null)"
ck "第一次装失败：新资源包回到工作目录" new-a "$(cat "$R/job/lib/G/资源包/a.bin" 2>/dev/null)"
"$T/t" rollback "$R" > /dev/null 2>&1; rm -rf "$R/job"
ck "第一次装失败后放弃：回收空目录 5 个（wire/<号>、wire、games/<号>、program、lib/G）" "5 -1" "$("$T/t" drop "$R" "$R/docs" 2>/dev/null)"
ck "第一次装失败后放弃：只剩各款共用的游戏库根 lib/（这一款的资源包、空目录、种子都不留）" "./lib " "$(cd "$R" && find . -mindepth 1 | sort | tr '\n' ' ')"
# ④ 装好后：再调退回不动（catalogue.json 已换上 = 已装好），放弃回收不碰已装好的这一款
R="$T/done"; lib_old "$R"; job_new "$R"; "$T/t" install "$R" 0 > /dev/null 2>&1
mkdir -p "$R/job/trash/data"; printf 'x' > "$R/job/trash/data/a.bin"   # 装好后 trash 没删成（被杀在最后一步）
ck "装好后退回：返回 0、不动游戏库" "0 -1" "$("$T/t" rollback "$R" 2>/dev/null)"
ck "装好后退回：仍是新版、trash 已清" 'new-a无' "$(cat "$R/lib/G/资源包/a.bin")$([ -e "$R/job/trash" ] && echo 有 || echo 无)"
mkdir -p "$R/docs/wire/0100000000001000"; printf 'seed' > "$R/docs/wire/0100000000001000/pso_cloud.tsv"
ck "装着这一款时放弃回收：不动种子" "0 -1 seed" "$("$T/t" drop "$R" "$R/docs" 2>/dev/null) $(cat "$R/docs/wire/0100000000001000/pso_cloud.tsv")"
echo "onphone_install 单测：$ok 过、$bad 红"
[ $bad = 0 ]
