#!/bin/bash
# 门禁只看：*.swift *.m *.mm *.h *.c tests/offscreen_scale_lint_test.py
# 离屏出图一律固定倍率：仓里直接调 bitmapImageRepForCachingDisplay（倍率随主屏，门禁机拔插屏幕就改读数）就红。
# 先跑扫描器自己的负对照，再扫全仓：bash tests/offscreen_scale_lint_test.sh
H=$(cd "$(dirname "$0")/.." && pwd) || exit 1
python3 -B -m unittest "$H/tests/offscreen_scale_lint_test.py" 2>&1 | tail -20
exit "${PIPESTATUS[0]}"
