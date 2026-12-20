#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/run.sh 默认档按 standalone/*.sh 通配逐个跑。
# 共用通道重开夹具，单独跑跨段、插队和配对撤销，产物目录分开。
set -euo pipefail
exec bash "$(dirname "$0")/pd-reopen-exact.sh" segments
