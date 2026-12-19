#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁只看：android/tests/vk/ccshim/cc android/tests/vk/run.sh android/tests/vk/fixture_pool.sh
# 安卓 Vulkan 夹具真实依赖的记录（12-18，门禁按它决定夹具步合入前跑）。用小 C 文件真编，约 3 秒。期望手写：
#   ① 经 ccache 拆编：夹具 fx-a 用两个 .c 出可执行文件 → fx-a.deps 恰好是 src/a.c src/b.c inc/h1.h inc/h2.h（a.c 含 h1、h1 含 h2；b.c 不含头）；
#      build/ 下生成的 gen.c 与系统头不记
#   ② 原样直编（关 ccache）单个 .c：记 .c 和它含的头；多个 .c 只记 .c
#   ③ 不出可执行文件（-c）不记；没设 S2A_VK_DEPS_DIR 不记、照样编得出来
#   ④ 链接失败（未定义符号）→ 退非 0、不记（门禁按绿那次的记录取依赖）
#   ⑤ vk_deps_dump：每个夹具一行「[vk 依赖] 名 路径…」、去重排序，只由设目录的那层打，打完删目录
#   负对照：垫片去掉 -MMD（只记 .c、不记头）→ ① 的断言必须抓得到（头文件漏记）；改前的垫片（不认 S2A_VK_DEPS_DIR）跑本单测 ①②⑤ 不通
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); bad=0; trap 'rm -rf "$T"' EXIT
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
SHIM=${VK_DEPS_SHIM:-$H/android/tests/vk/ccshim/cc}
command -v cc > /dev/null || { echo "未跑：没有 cc"; exit 75; }
R=$T/repo; mkdir -p "$R/src" "$R/inc" "$R/build"
printf '#include "h2.h"\n#define H1 1\n' > "$R/inc/h1.h"; printf '#define H2 2\n' > "$R/inc/h2.h"
printf '#include <stdio.h>\n#include "h1.h"\nint b(void);\nint main(void){printf("%%d\\n", H1 + H2 + b());return 0;}\n' > "$R/src/a.c"
printf 'int b(void){return 3;}\n' > "$R/src/b.c"; printf 'int g(void){return 4;}\n' > "$R/build/gen.c"
printf 'int missing(void);\nint main(void){return missing();}\n' > "$R/src/bad.c"
export S2A_VK_REAL_CC=$(command -v cc) S2A_VK_OBJDIR=$T/objs S2A_VK_REPO=$R CCACHE_DIR=$T/ccache
D=$T/deps; mkdir "$D"
run() { (cd "$R" && env "$@") > "$T/o" 2>&1; }
want=$(printf 'inc/h1.h\ninc/h2.h\nsrc/a.c\nsrc/b.c')
if command -v ccache > /dev/null; then
  run S2A_VK_DEPS_DIR=$D S2A_VK_FIXTURE=fx-a bash "$SHIM" -I inc src/a.c src/b.c "$R/build/gen.c" -o "$T/a.out"; r=$?
  got=$(sort -u "$D/fx-a.deps" 2> /dev/null)
  ck "① 拆编出可执行文件：记下 .c 与 -MMD 报的头、不记 build/ 与系统头（rc=${r}，记了：$(tr '\n' ' ' <<< "$got")）" '[ $r = 0 ] && [ "$got" = "$want" ] && [ "$("$T/a.out")" = 6 ]'
else echo "跳 ①（没有 ccache，拆编不走）"; fi
run S2A_VK_DEPS_DIR=$D S2A_VK_FIXTURE=fx-b S2A_VK_CCACHE=0 bash "$SHIM" -I inc src/a.c src/b.c -o "$T/b.out"; r=$?
got=$(sort -u "$D/fx-b.deps" 2> /dev/null)
ck "② 原样直编多个 .c：只记 .c（rc=${r}，记了：$(tr '\n' ' ' <<< "$got")）" '[ $r = 0 ] && [ "$got" = "$(printf "src/a.c\nsrc/b.c")" ]'
printf 'int main(void){return 0;}\n' > "$R/src/one.c"; printf '#include "h2.h"\n' >> "$R/src/one.c"
run S2A_VK_DEPS_DIR=$D S2A_VK_FIXTURE=fx-c S2A_VK_CCACHE=0 bash "$SHIM" -I inc src/one.c -o "$T/c.out"; r=$?
got=$(sort -u "$D/fx-c.deps" 2> /dev/null)
ck "② 原样直编单个 .c：记 .c 和它含的头（rc=${r}，记了：$(tr '\n' ' ' <<< "$got")）" '[ $r = 0 ] && [ "$got" = "$(printf "inc/h2.h\nsrc/one.c")" ]'
run S2A_VK_DEPS_DIR=$D S2A_VK_FIXTURE=fx-d bash "$SHIM" -I inc -c src/b.c -o "$T/b.o"; r=$?
ck "③ 只编目标文件（-c）不记（rc=${r}）" '[ $r = 0 ] && [ ! -e "$D/fx-d.deps" ]'
run S2A_VK_FIXTURE=fx-e bash "$SHIM" -I inc src/a.c src/b.c -o "$T/e.out"; r=$?
ck "③ 没设 S2A_VK_DEPS_DIR：照样编出、不记（rc=${r}）" '[ $r = 0 ] && [ -x "$T/e.out" ] && [ ! -e "$D/fx-e.deps" ]'
run S2A_VK_DEPS_DIR=$D S2A_VK_FIXTURE=fx-f bash "$SHIM" src/bad.c src/b.c -o "$T/f.out"; r=$?
ck "④ 链接失败（未定义符号）→ 退非 0、不记（rc=${r}）" '[ $r != 0 ] && grep -q missing "$T/o" && [ ! -e "$D/fx-f.deps" ]'
# ⑤ run.sh 里的 vk_deps_dump 原文取出来跑
eval "$(sed -n '/^vk_deps_dump() {/,/^}/p' "$H/android/tests/vk/run.sh")"
printf 'src/b.c\nsrc/a.c\nsrc/a.c\n' > "$D/zz.deps"
o=$(S2A_VK_DEPS_DIR=$D S2A_VK_DEPS_OWNER=999999 vk_deps_dump)
ck "⑤ 不是设目录的那层：不打、不删" '[ -z "$o" ] && [ -d "$D" ]'
o=$(S2A_VK_DEPS_DIR=$D S2A_VK_DEPS_OWNER=$$ vk_deps_dump)
ck "⑤ 设目录的那层：每个夹具一行、去重排序，打完删目录（$(grep -c . <<< "$o") 行）" 'grep -qx "\[vk 依赖\] zz src/a.c src/b.c " <<< "$o" && grep -q "^\[vk 依赖\] fx-b " <<< "$o" && [ ! -d "$D" ]'
if command -v ccache > /dev/null && [ -z "${VK_DEPS_SHIM:-}" ]; then
  echo "【负对照开始】"
  sed 's/\${deps_file:+-MMD -MF "\$o.d"}//' "$SHIM" > "$T/cc_nomd"; D=$T/deps2; mkdir "$D"
  run S2A_VK_DEPS_DIR=$D S2A_VK_FIXTURE=fx-a bash "$T/cc_nomd" -I inc src/a.c src/b.c -o "$T/n.out"
  got=$(sort -u "$D/fx-a.deps" 2> /dev/null)
  if [ "$got" = "$want" ]; then echo "FAIL: 负对照没抓到：去掉 -MMD 后仍记全了头文件"; bad=1; else echo "负对照·预期：去掉 -MMD 只记下 $(tr '\n' ' ' <<< "$got")，头文件漏记被抓到"; fi
  grep -q 'deps_file:+-MMD' "$SHIM" || { echo "FAIL: 垫片里找不到 -MMD 那一处，负对照没改到东西"; bad=1; }
  echo "【负对照结束】"
fi
[ $bad = 0 ] && echo "夹具依赖记录：全通" || echo "夹具依赖记录：有不通"; exit $bad
