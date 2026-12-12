#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/run.sh 默认档按 standalone/*.sh 通配逐个跑，单跑用 --hmma-gather
#   料（真编译器出的计算 SPIR-V）由宿主在 run.sh 里出到 build/hmma（要 dotnet，容器里没有）；缺料时测试报缺哪份并退出非零
set -euo pipefail
repo=$(cd "$(dirname "$0")/../../../.." && pwd)
args=(--cc "${CC:-cc}")
if [ -n "${GLSLC:-}" ] && [ -x "$GLSLC" ]; then args+=(--shader-tools "$(dirname "$GLSLC")"); fi
test_path="$repo/android/tests/hmma_gather_test.py"
python3 "$test_path" "${args[@]}"
if baseline=$(python3 "$test_path" "${args[@]}" --baseline 2>&1); then
    echo 'HMMA 负对照意外通过'
    exit 1
fi
echo '【负对照开始】'
printf '%s\n' "$baseline"
echo '【负对照结束】'
[[ "$baseline" == *'AssertionError: HMMA calls remaining: expected 0, got 2'* ]]
