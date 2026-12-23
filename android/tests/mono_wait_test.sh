#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# ① mono_wait.h 行为：墙钟前跳不提前醒（带负对照）。只在 Linux 跑（--wrap 与 pthread_cond_clockwait；macOS 走宿主兜底分支，不在此验）。
# 源码检查（生产代码不按墙钟算等待截止）挪到 tests/wallclock_wait_lint_test.sh：范围扩到 runtime/src 与 graphics，改这些目录就跑。
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
if [ "$(uname -s)" != Linux ]; then echo "本机跳过行为用例（只在 Linux 跑）"; exit 0; fi
cc -std=c11 -D_GNU_SOURCE -O1 -Wall -Wextra -Werror -Wl,--wrap=clock_gettime -o "$out/t" "$repo/android/tests/mono_wait_test.c" -lpthread
echo "【负对照开始】老写法（墙钟截止 + 缺省条件变量）在墙钟前跳下应立刻醒：证明模拟复现了缺陷"
"$out/t" neg
echo "【负对照结束】"
"$out/t"
