#!/bin/bash
# 门禁只看：runtime/src/* runtime/include/* android/test.sh android/tools/gate_keys.py android/tools/gate_keys.tsv tests/runtime_gcc_werror_test.sh
# 安卓整套里编到 runtime/src 的宿主编译行，用 GNU gcc 原样旗标（-Werror）做一遍语法级编译（约 5 秒）：bash tests/runtime_gcc_werror_test.sh
#   起因（12-15）：runtime/src/pack_apply.c 一行里写两条 if，gcc 13 报 misleading-indentation（-Werror 即红），Mac 的 clang 不报。
#   安卓钩子 runtime-host 键哪台有空派哪台，近期都落在 Mac 上，门禁一直绿；整套在 Linux 上跑才红。
#   本步只编不跑、不链接：编译行从 android/tools/gate_keys.py plan 静态列出（test.sh 新加编 runtime 源的行自动跟上，不手抄名单），
#   取宿主编译器（${CC:-cc}）那些行，换成 gcc 并加 -fsyntax-only、去掉 -o 与链接库。交叉编译行（NDK）不在此列。
#   要真 GNU gcc（macOS 的 gcc 是 clang 的别名、抓不到这一类）：找不到 → 退 75（环境未就绪），门禁只派 Linux 台。
set -u
cd "$(dirname "$0")/.." || exit 1
GCC=${S2A_GCC:-gcc}
"$GCC" --version 2> /dev/null | head -1 | grep -q 'gcc' && ! "$GCC" --version 2> /dev/null | grep -qi clang \
    || { echo "环境未就绪：要 GNU gcc（${GCC} 不是 gcc 或是 clang 别名），本步只在 Linux 门禁机跑"; exit 75; }
T=$(mktemp -d "${TMPDIR:-/tmp}/rt-gcc.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT
fail=0

# 负对照：同一行两条 if（与 pack_apply.c:674 同一形状）——这一份 gcc 必须编红，证明真在用 GNU gcc、这一类真抓得到
echo "【负对照开始】"
printf 'int f(int *a, int *b, int x) {\n    if (a) *a = x; if (b) *b = x;\n    return x;\n}\n' > "$T/neg.c"
if "$GCC" -fsyntax-only -std=gnu11 -Wall -Wextra -Werror "$T/neg.c" > "$T/neg.out" 2>&1; then
    echo "【负对照结束】"; echo "【红】负对照没红：${GCC} 对同一行两条 if 不报 misleading-indentation，本步抓不到这一类"; exit 1
fi
grep -q 'misleading-indentation' "$T/neg.out" || { echo "【负对照结束】"; echo "【红】负对照红了但不是 misleading-indentation："; head -5 "$T/neg.out"; exit 1; }
echo "负对照必红通过：同一行两条 if → misleading-indentation"
echo "【负对照结束】"

python3 android/tools/gate_keys.py plan > "$T/plan" || { echo "【红】gate_keys.py plan 失败"; exit 1; }
n=0
while IFS=$'\t' read -r line key cmd; do
    case $cmd in '${CC:-cc} '*) ;; *) continue;; esac
    case $cmd in *runtime/src/*) ;; *) continue;; esac
    # 去掉开头编译器、-o 及其参数、链接库；其余旗标原样
    read -r -a a <<< "${cmd#'${CC:-cc} '}"
    args=(); skip=
    for x in "${a[@]}"; do
        [ -n "$skip" ] && { skip=; continue; }
        case $x in -o) skip=1;; -l*|-Wl,*|-shared|-pthread) ;; *) args+=("$x");; esac
    done
    n=$((n + 1))
    if "$GCC" -fsyntax-only "${args[@]}" > "$T/o" 2>&1; then
        echo "通 android/test.sh:${line}（${key}）"
    else
        echo "【红】android/test.sh:${line}（${key}）gcc -Werror 编不过："; sed 's/^/    | /' "$T/o" | head -20; fail=1
    fi
done < "$T/plan"
[ $n -gt 0 ] || { echo "【红】一条编到 runtime/src 的宿主编译行都没挑出来（plan 格式变了？）——0 条当不了绿"; exit 1; }
[ $fail = 0 ] && echo "runtime gcc -Werror：${n} 条编译行全过" || { echo "runtime gcc -Werror：有编不过的（共 ${n} 条）"; exit 1; }
