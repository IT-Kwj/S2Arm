#!/bin/bash
# 门禁覆盖：graphics/tools/direct/dsh/batch/Stall.cs graphics/tools/direct/dsh/batch/Build.cs graphics/tools/direct/tests/t_metal_stall.py tests/metal_stall_test.sh
# Metal 单次编译按「真无进展」停（#2875）：Stall.Watch 判定 + macOS 真进程（一直算的不停、一直睡的按 idle 停）；期望见 t_metal_stall.py 文件头
set -eu
H=$(cd "$(dirname "$0")/.." && pwd)
PY=${S2A_PY:-$HOME/.s2arm/venv/bin/python3}
PYTHONDONTWRITEBYTECODE=1 "$PY" "$H/graphics/tools/direct/tests/t_metal_stall.py"
