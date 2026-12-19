#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# 门禁间接：android/tests/vk/run.sh 默认逐个执行 standalone/*.sh，也可用 --fence-waiters 单跑。
set -euo pipefail
cd "$(dirname "$0")/../../../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
inc=()
for d in android/tests/vkhost build/c883-ndk graphics/nvn graphics/nvn/replay graphics/nvn/gfx/nvn graphics/nvn/gfx/nvn/include android/native android/native/nvn android/native/direct runtime/include; do inc+=("-I$d"); done
for case in base threshold minimum failure device stop; do
    python3 - "$case" > "$out/fence_subject.inc" <<'PY'
from pathlib import Path
import sys
s = Path("android/native/nvn/backend_vulkan.c").read_text()
cases = {
    "stop": ("!g_open || g.closing || g.stop", "!g_open || g.closing"),
    "threshold": ("g.completed >= g.min_waiter_target", "1"),
    "minimum": ("if (!timeout_ns || wait_rc == ETIMEDOUT) {", "if (!timeout_ns || wait_rc == ETIMEDOUT) { g.min_waiter_target = 0;"),
    "failure": ("vk->failed = signal;\n    terminal_notify_locked();", "vk->failed = signal;\n    pthread_cond_broadcast(&g_cv);"),
    "device": ("g.device_lost = 1;\n    terminal_notify_locked();", "g.device_lost = 1;\n    fence_notify_locked(1);"),
}
if sys.argv[1] != "base":
    old, new = cases[sys.argv[1]]
    assert s.count(old) == 1
    s = s.replace(old, new)
    if sys.argv[1] == "stop":
        s = s.replace("if (g.closing || g.stop) {", "if (g.closing) {")
print(s)
PY
    cc -std=c11 -O1 -Wall -Wextra -Werror -Wno-unused-parameter -ffunction-sections -fdata-sections \
        -DS2A_ANDROID_VK_BACKEND_NVN_VK=1 "-I$out" "${inc[@]}" android/tests/vk/t_fence_waiters.c \
        -Wl,--gc-sections,--wrap=pthread_cond_broadcast,--wrap=pthread_cond_timedwait -lvulkan -lpthread -lm -o "$out/test"
    if [ "$case" = base ]; then
        timeout 20 "$out/test"
        echo '【负对照开始】'
    else
        rc=0
        timeout 20 "$out/test" >"$out/log" 2>&1 || rc=$?
        if [ "$rc" != 1 ] || ! grep -Fxq "RED $case" "$out/log"; then cat "$out/log"; exit 1; fi
        echo "变异 $case 命中对应断言"
    fi
done
echo '【负对照结束】'
