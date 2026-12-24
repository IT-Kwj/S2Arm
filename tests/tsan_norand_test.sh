#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁覆盖：android/tools/nvn_vk_bcdec_pool_sanitizers.sh android/tests/vk/standalone/gpl-warm.sh android/tools/nvk_pipe_async_draw_test.sh android/tests/vk/run.sh android/tests/pipe_ht_test.py android/tests/nvk_shader_pool_test.py graphics/nvn/tests/gwp_seq_mutation_test.py runtime/tests/mk/pool_find_concurrent.mk android/tests/run_dq_queue.sh android/tests/run_gpl_warm_tsan.sh android/tools/nvn_warm_test.sh tests/tsan_norand_test.sh
# 起 ThreadSanitizer 程序的地方在 Linux 上都关掉本进程的地址随机化（setarch -R）再跑：
#   mmap_rnd_bits 调高的内核（WSL2 / Ubuntu 24.04 为 32）上 gcc 13 的 TSan 起进程就 FATAL「unexpected memory mapping」（退出码 66），
#   而且时好时坏——一台 WSL2 实测 40 次裸跑坏 33 次、setarch -R 坏 0 次；裸跑探针碰巧过了、正式跑照样坏。
#   ① 全仓库扫：.sh / .py / .mk 里编 TSan 程序的文件都引用 setarch（新加 TSan 入口忘了关 → 红）；
#      例外只有手写的纯 macOS 文件（下表），并核它确实只在 Darwin 下编
#   ② gpl-warm.sh 先试 setarch、再试裸跑（裸跑先试会被碰巧过的探针骗）
#   ③ vk/run.sh --tsan 在 Linux 上整脚本重起一次，靠 /proc/self/personality 的 ADDR_NO_RANDOMIZE（0x0040000）位防重起成环
#   负对照：造一个编 TSan 却不引用 setarch 的文件，扫描要认出它；把 gpl-warm 的顺序改回裸跑在先，② 要红
set -u; cd "$(dirname "$0")/.." || exit 1
bad=0
ok() { echo "通 $1"; }
no() { echo "【红】$1"; bad=1; }
TSAN_RE="sanitize=thread|for sanitizer in [a-z ]*thread|for san in \\([^)]*'thread'|const='thread'"
# 纯 macOS：Objective-C + Metal，整段在 ifeq ($(S2A_UNAME),Darwin) 里
MAC_ONLY="runtime/tests/mk/nvn_eager_drop.mk"
scan() {   # 读标准输入的文件名，打出编 TSan 却不引用 setarch 的（例外表除外）
    local f
    while IFS= read -r f; do
        case " $MAC_ONLY " in *" $f "*) continue ;; esac
        grep -Eq "$TSAN_RE" "$f" && ! grep -q setarch "$f" && echo "$f"
    done
    return 0
}
files() { git ls-files -- '*.sh' '*.py' '*.mk' | grep -v '^tests/tsan_norand_test.sh$'; }

# ① 全仓库扫
n=$(files | xargs grep -lE "$TSAN_RE" 2> /dev/null | wc -l | tr -d ' ')
miss=$(files | scan)
if [ "$n" -ge 10 ] && [ -z "$miss" ]; then ok "① 编 TSan 的 ${n} 个文件都关地址随机化（例外 1 个纯 macOS）"; else no "① 扫到 ${n} 个（期望 ≥ 10），没引用 setarch 的：${miss:-无}"; fi
for f in $MAC_ONLY; do
    if grep -q 'ifeq ($(S2A_UNAME),Darwin)' "$f" && grep -q 'sanitize=thread' "$f"; then ok "① 例外 ${f} 确是 Darwin 下才编"; else no "① 例外 ${f} 不再是纯 macOS，要从例外表拿掉并关地址随机化"; fi
done

# ② gpl-warm 的先后
gpl=android/tests/vk/standalone/gpl-warm.sh
order() { grep -nE 'setarch "\$\(uname -m\)" -R "\$out/tsan_probe"|^ *(el)?if "\$out/tsan_probe"' "$1" | head -1 | grep -q setarch; }
if order "$gpl"; then ok "② gpl-warm 先试 setarch"; else no "② gpl-warm 裸跑探针在先"; fi

# ③ vk/run.sh --tsan 重起
vk=android/tests/vk/run.sh
if grep -q 'exec setarch "$(uname -m)" -R bash "$0" "$@"' "$vk" && grep -q '/proc/self/personality) & 0x0040000' "$vk"; then ok "③ vk/run.sh --tsan 整脚本关地址随机化重起、按 personality 位防成环"; else no "③ vk/run.sh --tsan 没有重起或没有防成环"; fi

echo "【负对照开始】"
t=$(mktemp -d "${TMPDIR:-/tmp}/tsan_norand.XXXXXX") || exit 1
trap 'rm -rf "$t"' EXIT
printf 'cc -fsanitize=thread x.c -o x && ./x\n' > "$t/neg.sh"
printf 'import subprocess\nflags = ["-fsanitize=thread"]\nsubprocess.run(["./x"])\n' > "$t/neg.py"
got=$(printf '%s\n%s\n' "$t/neg.sh" "$t/neg.py" | scan | wc -l | tr -d ' ')
if [ "$got" = 2 ]; then ok "负对照：编 TSan 不关地址随机化的 2 个样本都认出"; else no "负对照：只认出 ${got}/2"; fi
python3 - "$gpl" "$t/gpl_neg.sh" << 'PY'
import sys
s = open(sys.argv[1]).read()
a = '    if command -v setarch >/dev/null 2>&1 && setarch "$(uname -m)" -R "$out/tsan_probe" >/dev/null 2>&1; then\n        tsan_runner=(setarch "$(uname -m)" -R env)\n    elif "$out/tsan_probe" >/dev/null 2>&1; then\n        tsan_runner=(env)\n'
b = '    if "$out/tsan_probe" >/dev/null 2>&1; then\n        tsan_runner=(env)\n    elif command -v setarch >/dev/null 2>&1 && setarch "$(uname -m)" -R "$out/tsan_probe" >/dev/null 2>&1; then\n        tsan_runner=(setarch "$(uname -m)" -R env)\n'
assert s.count(a) == 1, 'gpl-warm 锚点变了，同步这里'
open(sys.argv[2], 'w').write(s.replace(a, b))
PY
if order "$t/gpl_neg.sh"; then no "负对照：裸跑在先的 gpl-warm 没认出"; else ok "负对照：裸跑在先的 gpl-warm 认出"; fi
echo "【负对照结束】"

[ "$bad" = 0 ] && echo "✓ tsan_norand：全通" || echo "✗ tsan_norand：有不通"
exit "$bad"
