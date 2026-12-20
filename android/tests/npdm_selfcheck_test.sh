#!/usr/bin/env bash
# 起局按 NPDM 停 32 位款（#3323）：① 宿主编 selfcheck_android.inc 逐条核放行 / 停局与原因开头，日志行写出读到的指令集与地址空间类型；
#   ② runtime.c 在装模块（s2a_npdm_ounce / s2a_mem_init）之前调它；外壳 PlayerError 认的两个开头与原生串一致（都换成「32 位游戏」一句）、六种语言都有停局句。
#   三个负对照：去掉指令集判断、装模块后才调、外壳短语与原生串对不上，都必须红。
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$repo/build/npdm-selfcheck"
out=$(mktemp -d "$repo/build/npdm-selfcheck/run.XXXXXXXX")
trap 'rm -rf "$out"' EXIT
mkdir -p "$out/src/android/native/runtime/platform" "$out/src/android/tests" "$out/npdm"
cp "$repo/android/native/runtime/platform/selfcheck_android.inc" "$out/src/android/native/runtime/platform/"
cp "$repo/android/tests/npdm_selfcheck_test.c" "$out/src/android/tests/"
cp "$repo/android/native/runtime/runtime.c" "$repo/android/app/src/main/java/org/s2arm/android/PlayerError.java" "$out/"
run() {   # 编译并跑夹具，再核日志行
  ${CC:-cc} -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I "$repo/runtime/src" -I "$repo/runtime/include" \
    "$out/src/android/tests/npdm_selfcheck_test.c" -o "$out/t" || return 1
  "$out/t" "$out/npdm" 2> "$out/log" || return 1   # 负对照在 && 里跑、set -e 不管用：每步显式返回
  grep -q '指令集 AArch32｜地址空间类型 2（32 位无保留区）' "$out/log" || { echo "【红】日志里没有读到的指令集与地址空间类型"; cat "$out/log"; return 1; }
}
contract() {
  python3 - "$out/runtime.c" "$out/PlayerError.java" "$out/src/android/native/runtime/platform/selfcheck_android.inc" "$repo/android/app/src/main/res" <<'PY'
import os, re, sys
rt, j, inc, res = (open(p).read() if i < 3 else p for i, p in enumerate(sys.argv[1:]))
call, ounce, mem = rt.find('if (!s2a_selfcheck_npdm(npdm)) return failed('), rt.find('s2a_npdm_ounce(npdm)'), rt.find('s2a_mem_init(npdm)')
if call < 0 or ounce < 0 or mem < 0 or not call < ounce < mem:
    sys.exit('FAIL: runtime.c does not stop on the NPDM selfcheck before loading modules')
for java, macro in (('NPDM_AARCH32', 'S2A_NPDM_AARCH32_WHY'), ('NPDM_AS32', 'S2A_NPDM_AS32_WHY')):
    a = re.search(java + r'\s*=\s*"([^"]+)"', j); b = re.search(r'#define ' + macro + r'\s+"([^"]+)"', inc)
    if not a or not b or a.group(1) != b.group(1):
        sys.exit('FAIL: PlayerError.' + java + ' is not the native ' + macro)
for d in sorted(os.listdir(res)):
    p = os.path.join(res, d, 'strings.xml')
    if d.startswith('values') and os.path.exists(p) and 'player_err_vulkan10_next' in open(p).read():
        s = open(p).read()
        for k in ('player_err_32bit', 'player_err_32bit_next'):
            if '<string name="' + k + '">' not in s: sys.exit('FAIL: ' + d + ' has no ' + k)
print('PASS: runtime.c stops before loading modules; shell phrases match native reasons; every locale has the stop sentences')
PY
}
run; contract
neg() {   # $1 名字 $2 文件 $3 原文 $4 替换 $5 期望的失败文本
  cp "$2" "$2.orig"
  python3 - "$2" "$3" "$4" <<'PY'
import sys; p, a, b = sys.argv[1:]; s = open(p).read(); assert s.count(a) == 1, a; open(p, 'w').write(s.replace(a, b))
PY
  if { run && contract; } > "$out/mutant.log" 2>&1; then echo "【红】负对照没红（$1）" >&2; exit 1; fi
  grep -q "$5" "$out/mutant.log" || { cat "$out/mutant.log" >&2; echo "【红】负对照红的地方不对（$1）" >&2; exit 1; }
  echo "负对照·预期：$1 → 红在「$5」"
  mv "$2.orig" "$2"
}
echo "【负对照开始】"
neg '去掉指令集判断' "$out/src/android/native/runtime/platform/selfcheck_android.inc" '    if (!a64) {' '    if (0) {' 'NPDM 标志 0x04 魔数 META：期望 停局：unsupported game: 32-bit (AArch32)'
neg '装模块后才调' "$out/runtime.c" '    if (!s2a_selfcheck_npdm(npdm)) return failed(S2A_RUNTIME_SELFCHECK, 0, s2a_selfcheck_hint());
' '' 'FAIL: runtime.c does not stop'
neg '外壳短语与原生串不一致' "$out/PlayerError.java" 'NPDM_AS32 = "unsupported game: 32-bit address space"' 'NPDM_AS32 = "unsupported game: 32 bit address space"' 'FAIL: PlayerError.NPDM_AS32'
echo "【负对照结束】"
echo "PASS: npdm_selfcheck_test"
