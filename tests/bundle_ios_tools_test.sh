#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁覆盖：launchers/linux/bundle_ios.py pack/jobs/devcert.py tests/bundle_ios_tools_test.py
set -eu
R=$(cd "$(dirname "$0")/.." && pwd)
PY=${S2A_PYTHON:-${S2A_PY:-python3}}
exec "$PY" -B "$R/tests/bundle_ios_tools_test.py" -v
