#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁覆盖：tools/nostall.py pack/jobs/winproc.py tests/test_nostall_win.py
# 无进展看门狗被外层 TerminateProcess 时命令那棵树跟着全没（Windows 真跑，见 tests/test_nostall_win.py）；Mac / Linux 只核作业对象封装能按路径装上
exec "${S2A_PY:-python3}" -B "$(dirname "$0")/test_nostall_win.py"
