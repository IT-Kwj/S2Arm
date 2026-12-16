#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# GPL 并行预热池（android/native/gfx_plat/nvk_gpl_warm.inc）的 ThreadSanitizer 用例：nvk_gpl_warm_test.c 头注第 4 条
# 「快速起停在 -fsanitize=thread 下零竞争、零释放后使用」的实跑。android/test.sh 那一步是普通编译，证不了这一条。
#   正控：真实现用 TSan 编，不带任何抑制表，必须零报告；
#   负控：变异一份临时 .inc——工作线程退出时数「已退出工作线程数」（workers_done）不拿 eff_mu——必须报 ThreadSanitizer 警告。
#     这一处每个工作线程退出时必走，且之后不再拿任何锁：快速起停（Test 5，3 个工作线程 × 50 轮）里两个工作线程的 ++ 之间
#     没有任何先行关系，TSan 按先行关系判、不靠线程碰巧交错，每轮都报。
#     以前两版变异都靠交错：「先销毁队列锁再 join」macOS 上卡住不报；「不 join 就释放」要工作线程在释放后恰好醒来碰到池才报，
#     工作线程没醒就停在已释放的条件变量上、等满 60 秒（12-16 main 2a578361d 一红一绿，rc=124）。
#     预热池自己销毁 q_mu / eff_mu / 两个条件变量；Vulkan 用例的 tsan.supp 全局压 race:pthread_mutex_destroy，
#     所以这里不用抑制表，销毁类竞态要能报出来。
#   没有能跑的 TSan 运行时（新内核随机映射超出假设且没有 setarch）就跳过，不算红。
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$repo/build/gpl-warm-tsan"
out=$(mktemp -d "$repo/build/gpl-warm-tsan/run.XXXXXX")
trap 'rm -rf "$out"' EXIT
a="$repo/android"
build() {   # $1 = 可执行文件，$2 = 额外的 -I（变异 .inc 所在目录，排在前面先找到）
    local exe=$1 mdir=$2 extra=()
    if [ -n "$mdir" ]; then extra=(-I "$mdir"); fi
    cc -std=gnu11 -O1 -g -fsanitize=thread -Wall -Wextra -Werror "${extra[@]}" \
        -I "$a/native" -I "$a/native/nvn" -I "$a/native/gfx_plat" \
        -I "$repo/graphics/nvn/gfx/nvn" -I "$repo/graphics/nvn/gfx/nvn/include" -I "$repo/graphics/nvn/replay" \
        -I "$repo/graphics/nvn/third_party/vulkan-headers/include" -I "$repo/runtime/src" \
        "$a/tests/nvk_gpl_warm_test.c" "$repo/runtime/src/s2a_sha256.c" -lpthread -o "$exe"
}
tsan_pre=(); tsan_ok=0
if echo 'int main(void){return 0;}' | cc -fsanitize=thread -x c - -o "$out/tsan_probe" 2>/dev/null; then
    if command -v setarch >/dev/null && setarch "$(uname -m)" -R "$out/tsan_probe" 2>/dev/null; then
        tsan_ok=1; tsan_pre=(setarch "$(uname -m)" -R)
    elif "$out/tsan_probe" 2>/dev/null; then tsan_ok=1
    fi
fi
if [ "$tsan_ok" -ne 1 ]; then echo '【跳过】GPL 预热池 TSan：本机没有能跑的 TSan 运行时'; exit 0; fi
run() {   # $1 = 可执行文件，$2 = 日志，$3 = 时限秒（缺省 300）；返回码留在 rc
    set +e
    TSAN_OPTIONS="halt_on_error=1:exitcode=66" ${tsan_pre[@]+"${tsan_pre[@]}"} timeout "${3:-300}" "$1" >"$2" 2>&1
    rc=$?
    set -e
}
build "$out/real" ""
run "$out/real" "$out/log_real"
tail -n 3 "$out/log_real"
if [ "$rc" -ne 0 ] || grep -q 'WARNING: ThreadSanitizer' "$out/log_real"; then
    cat "$out/log_real" >&2; echo "【红】GPL 预热池 TSan 正控：rc=$rc" >&2; exit 1
fi
echo "【绿】GPL 预热池 TSan 正控：零报告（不带抑制表）"

echo '【负对照开始】GPL 预热池 TSan'
mkdir -p "$out/mut"
python3 - "$a/native/gfx_plat/nvk_gpl_warm.inc" "$out/mut/nvk_gpl_warm.inc" <<'PY'
import sys
s = open(sys.argv[1]).read()
old = ('    pthread_mutex_lock(&p->eff_mu);\n'
       '    const int last_worker = (++p->workers_done == p->workers_spawned);\n'
       '    pthread_mutex_unlock(&p->eff_mu);\n')
assert s.count(old) == 1, 'mutation anchor'
open(sys.argv[2], 'w').write(s.replace(old, '    const int last_worker = (++p->workers_done == p->workers_spawned);   // 变异：不拿 eff_mu\n'))
PY
build "$out/mut_exe" "$out/mut"
run "$out/mut_exe" "$out/log_mut" 60
if ! grep -q 'WARNING: ThreadSanitizer' "$out/log_mut"; then
    echo '【负对照结束】'
    cat "$out/log_mut" >&2; echo "【红】负对照：工作线程退出计数不拿锁，TSan 没报（rc=${rc}）" >&2; exit 1
fi
echo "【绿】负对照：工作线程退出计数不拿锁 → $(grep -m1 'WARNING: ThreadSanitizer' "$out/log_mut" | sed 's/^ *//')（rc=${rc}）"
echo '【负对照结束】'
