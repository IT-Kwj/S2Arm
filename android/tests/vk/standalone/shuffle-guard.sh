#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/run.sh 默认档按 standalone/*.sh 通配逐个跑
# 跨线程交换只读活跃线程改写（android/native/nvn/nvn_vk_shuffle_guard.h）的静态核对：编 8 个合成计算模块，
# 用独立写的审计核对改写前后「非一致控制流里没加保护的交换」数、最外层交换不动、改写结果与 32 宽改写后都过 spirv-val、
# 不改写的保持原字节，另有 3 个截断输入。不建设备。
set -euo pipefail
repo=$(cd "$(dirname "$0")/../../../.." && pwd)
[ -z "${1:-}" ] || exit 64
args=(--cc "${CC:-cc}")
if [ -n "${GLSLC:-}" ] && [ -x "$GLSLC" ]; then args+=(--shader-tools "$(dirname "$GLSLC")"); fi
python3 "$repo/android/tests/shuffle_guard_test.py" "${args[@]}"
