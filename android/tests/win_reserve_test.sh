#!/usr/bin/env bash
# 门禁覆盖：android/native/runtime/platform/vawin_android.inc runtime/include/s2a_window.h
# 安卓 / 鸿蒙地址窗口保留：75 GiB 一次成、75 GiB 不到退 72 GiB、两次都不到不持有（android/tests/win_reserve_test.c，保留由桩做）。
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$repo/build/win-reserve"
out=$(mktemp -d "$repo/build/win-reserve/run.XXXXXXXX")
trap 'rm -rf "$out"' EXIT
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -Wno-pointer-sign -I "$repo/runtime/src" -I "$repo/runtime/include" -I "$repo/android/native/runtime" -I "$repo" \
  "$repo/android/tests/win_reserve_test.c" -o "$out/t"
"$out/t" full
S2A_T_REFUSE_GIB=75 "$out/t" fallback
S2A_T_REFUSE_GIB=75,72 "$out/t" none
echo "win_reserve_test 通过"
