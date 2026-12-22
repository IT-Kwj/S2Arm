#!/bin/bash
# 编译并跑一代 Joy-Con 录制（说明见同目录 README.md）。用法：capture.sh hid|gc|list
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd); OUT=$ROOT/runtime/tests/fixtures/joycon1; BIN=$ROOT/build/tests/joycon1_capture
[ $# = 1 ] || { echo "用法：capture.sh hid|gc|list" >&2; exit 2; }
if pgrep -f "MacOS/S2ArmApple|MacOS/s2arm-host" > /dev/null; then echo "⚠️ S2Arm 或游戏还开着，也会向手柄发指令，录到的会混在一起；建议先退出再录（现在照录）"; fi
mkdir -p "$OUT" "$(dirname "$BIN")"
clang -fobjc-arc -O1 -o "$BIN" "$ROOT/tools/joycon1_capture/joycon1_capture.m" -framework AppKit -framework GameController -framework IOKit
"$BIN" "$1" "$OUT"
