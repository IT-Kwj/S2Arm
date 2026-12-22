#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁覆盖：pack/orch/oneclick_win.py pack/jobs/ipa.py pack/jobs/build.py pack/targets/android/adapter.py tests/direct_tool_error_test.py
# 直连库工具出错两层口径（内部按失败计、玩家只见普通提示，12-21）：python3 tests/direct_tool_error_test.py
exec "${S2A_PY:-python3}" -B "$(dirname "$0")/direct_tool_error_test.py"
