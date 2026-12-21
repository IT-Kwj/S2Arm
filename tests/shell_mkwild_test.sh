#!/bin/bash
# 门禁只看：pack/shell/closure.py pack/stage_inputs/shell.tsv Makefile *.mk *.c *.m *.mm *.cpp *.h *.hpp *.inc
# 壳输入表 make 通配核对（pack/shell/closure.py mkwild，不出壳的静态核对，约 0.5 秒）：bash tests/shell_mkwild_test.sh
# 起因（12-21）：graphics/gles-entry 新建 graphics/nvn/gfx/gles/gles_entry.c，「入」的 runtime/build.mk 里 $(wildcard … graphics/nvn/gfx/*/*.c …)
#   把它收进出壳读的源码清单，没登记进 pack/stage_inputs/shell.tsv；pyimports / csiblings / cincludes 都看不到 make 通配，
#   宽步「iOS 全量编译」被挪到合入后，main cec89112f 上才红。这里入车就拦。
# 期望（按 make 通配规则手写）：临时 git 仓库，表里「入 build.mk」「入 src/a」（整目录）
#   ① build.mk 写 $(wildcard src/*/*.c)，新建 src/b/x.c 没登记 → 红，点名 src/b/x.c 与 build.mk
#   ② 登记「入 src/b」→ 绿；「不 src/b/x.c」同样算登记
#   ③ 没匹配到任何「入」文件的通配（$(wildcard tests/t_*.c)，单测目标）匹配到没登记的 tests/t_1.c → 不管
#   ④ make 的 * 不跨目录：src/*/*.c 不匹配 src/c/d/y.c → 不管
#   ⑤ 子目录 sub/Makefile 的 $(wildcard lib/*.h) 相对 sub/ 解析：sub/lib/k.h 没登记（同目录 sub/lib/j.h 已登记）→ 红；带变量的 $(wildcard $(X)/*.c) 跳过
#   ⑥ 不在表里的构建文件（没登记的 other.mk）里的通配不管
#   ⑦ 真仓库：当前表下 0 个漏登记
set -u
H=$(cd "$(dirname "$0")/.." && pwd); C=$H/pack/shell/closure.py; T=$(mktemp -d); bad=0
trap 'rm -rf "$T"' EXIT
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
R=$T/r; mkdir -p "$R/pack/stage_inputs" "$R/src/a" "$R/src/b" "$R/src/c/d" "$R/tests" "$R/sub/lib"; git -C "$R" init -q
run() { git -C "$R" add -A; o=$(python3 "$C" mkwild "$R" 2>&1); rc=$?; }
red() { grep "【红】" <<< "$o" | sed -E 's/^【红】([^：]+)：.*/\1/' | sort | tr '\n' ' '; }
printf '入\tbuild.mk\n入\tsrc/a\n' > "$R/pack/stage_inputs/shell.tsv"
printf 'SRCS := $(sort $(wildcard src/*/*.c))\nT := $(wildcard tests/t_*.c)\nV := $(wildcard $(X)/*.c)\n' > "$R/build.mk"
echo '// a' > "$R/src/a/a.c"; echo '// x' > "$R/src/b/x.c"; echo '// t' > "$R/tests/t_1.c"; echo '// y' > "$R/src/c/d/y.c"
printf 'O := $(wildcard src/*/*.c other/*.c)\n' > "$R/other.mk"
run; ck "① 新目录 src/b/x.c 没登记 → 红，点名它与 build.mk（rc=${rc}；红：$(red)）" '[ $rc = 1 ] && [ "$(red)" = "src/b/x.c " ] && grep -q "build.mk" <<< "$o"'
ck "③④⑥ 单测通配、跨目录、表外构建文件都不点名" '! grep -q "tests/t_1.c\|src/c/d/y.c" <<< "$o"'
printf '不\tsrc/b/x.c\n' >> "$R/pack/stage_inputs/shell.tsv"
run; ck "② 「不」行算登记 → 绿（rc=${rc}）" '[ $rc = 0 ]'
printf '入\tsub/Makefile\n入\tsub/lib/j.h\n' >> "$R/pack/stage_inputs/shell.tsv"; printf 'H := $(wildcard lib/*.h)\n' > "$R/sub/Makefile"
echo '// j' > "$R/sub/lib/j.h"; echo '// k' > "$R/sub/lib/k.h"
run; ck "⑤ 子目录 Makefile 相对自己目录：sub/lib/k.h 红（红：$(red)）" '[ $rc = 1 ] && [ "$(red)" = "sub/lib/k.h " ]'
o=$(python3 "$C" mkwild "$H" 2>&1); rc=$?
ck "⑦ 真仓库当前表 0 个漏登记（rc=${rc}；$(tail -1 <<< "$o")）" '[ $rc = 0 ]'
[ $bad = 0 ] && echo "壳输入表 make 通配核对单测全过"; exit $bad
