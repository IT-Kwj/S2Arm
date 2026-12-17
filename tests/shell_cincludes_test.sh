#!/bin/bash
# 门禁只看：pack/shell/closure.py pack/stage_inputs/shell.tsv *.c *.m *.mm *.cpp *.h *.hpp *.inc
# 壳输入表 C include 闭包核对（pack/shell/closure.py cincludes，不出壳的静态核对，约 0.3 秒）：bash tests/shell_cincludes_test.sh
# 起因（12-17）：fix/android-rewrite-gen 让「入」的 runtime/src/pack_apply.c 新 #include "../rewriter/rewrite_gen.h"、没登记进 pack/stage_inputs/shell.tsv，
#   入车两层都不出壳，到门禁「iOS 全量编译」的出壳闭包才红、整支退回。这里入车就拦。
# 期望（按 C 预处理规则手写）：临时 git 仓库，表里「入 src」（整目录）
#   ① src/a.c #include "../lib/g.h"，lib/g.h 没登记 → 红，点名 lib/g.h 与引用它的 src/a.c
#   ② 登记「入 lib/g.h」→ 绿
#   ③ 递归：已登记的 lib/g.h 再 #include "h2.h"（同目录），h2.h 没登记 → 红，点名 lib/h2.h
#   ④ 安卓分支：#if defined(__ANDROID__) || defined(__OHOS__) 里 include 的 droid/d.h 不算；#else 分支里的 lib/i.h 算 → 只点名 lib/i.h
#   ⑤ #ifdef __APPLE__ … #else include droid/e.h 不算；#ifndef __ANDROID__ 里的 lib/j.h 算
#   ⑥ 表外宏 #if FOO 判不了 → 两边都算：#if FOO 里的 lib/k.h 与 #else 里的 lib/l.h 都点名
#   ⑦ 尖括号 #include <stdio.h>、解析不到仓库文件的引号 include → 不管
#   ⑧ 真仓库：当前表下 0 个漏登记
set -u
H=$(cd "$(dirname "$0")/.." && pwd); C=$H/pack/shell/closure.py; T=$(mktemp -d); bad=0
trap 'rm -rf "$T"' EXIT
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
R=$T/r; mkdir -p "$R/pack/stage_inputs" "$R/src" "$R/lib" "$R/droid"; git -C "$R" init -q
run() { git -C "$R" add -A; o=$(python3 "$C" cincludes "$R" 2>&1); rc=$?; }
red() { grep "【红】" <<< "$o" | sed -E 's/^【红】([^：]+)：.*/\1/' | sort | tr '\n' ' '; }
printf '入\tsrc\n' > "$R/pack/stage_inputs/shell.tsv"
printf '#include <stdio.h>\n#include "nowhere.h"\n#include "../lib/g.h"\n' > "$R/src/a.c"; echo '// g' > "$R/lib/g.h"
run; ck "① lib/g.h 没登记 → 红，点名它与 src/a.c（rc=${rc}；红：$(red)）" '[ $rc = 1 ] && [ "$(red)" = "lib/g.h " ] && grep -q "src/a.c" <<< "$o"'
printf '入\tlib/g.h\n' >> "$R/pack/stage_inputs/shell.tsv"
run; ck "② 登记后绿；⑦ 尖括号与解析不到的不管（rc=${rc}）" '[ $rc = 0 ]'
echo '#include "h2.h"' > "$R/lib/g.h"; echo '// h2' > "$R/lib/h2.h"
run; ck "③ 递归：已登记 g.h 引的 lib/h2.h 点名（红：$(red)）" '[ $rc = 1 ] && [ "$(red)" = "lib/h2.h " ]'
echo '// g' > "$R/lib/g.h"; rm "$R/lib/h2.h"
printf '#if defined(__ANDROID__) || defined(__OHOS__)\n#include "../droid/d.h"\n#else\n#include "../lib/i.h"\n#endif\n' > "$R/src/b.c"
echo d > "$R/droid/d.h"; echo i > "$R/lib/i.h"
run; ck "④ 安卓分支不算、#else 算（红：$(red)）" '[ "$(red)" = "lib/i.h " ]'
printf '入\tlib/i.h\n' >> "$R/pack/stage_inputs/shell.tsv"
printf '#ifdef __APPLE__\n#else\n#include "../droid/e.h"\n#endif\n#ifndef __ANDROID__\n#include "../lib/j.h"\n#endif\n' > "$R/src/c.c"
echo e > "$R/droid/e.h"; echo j > "$R/lib/j.h"
run; ck "⑤ #ifdef __APPLE__ 的 #else 不算、#ifndef __ANDROID__ 算（红：$(red)）" '[ "$(red)" = "lib/j.h " ]'
printf '入\tlib/j.h\n' >> "$R/pack/stage_inputs/shell.tsv"
printf '#if FOO\n#include "../lib/k.h"\n#else\n#include "../lib/l.h"\n#endif\n' > "$R/src/d.c"; echo k > "$R/lib/k.h"; echo l > "$R/lib/l.h"
run; ck "⑥ 表外宏两边都算（红：$(red)）" '[ "$(red)" = "lib/k.h lib/l.h " ]'
o=$(python3 "$C" cincludes "$H" 2>&1); rc=$?
ck "⑧ 真仓库当前表 0 个漏登记（rc=${rc}）" '[ $rc = 0 ]'
[ $bad = 0 ] && echo "shell_cincludes 单测全过"; exit $bad
