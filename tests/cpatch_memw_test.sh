#!/bin/bash
# 金手指把读内存换成写内存（D-EJ4N）：pack/cpatch.py cheat_memw 认哪几条；夹具是玩家分享原文，期望手算。
# 门禁只看：pack/cpatch.py tests/cpatch_memw_test.py
# 门禁覆盖：pack/cpatch.py tests/cpatch_memw_test.py
set -eu
H=$(cd "$(dirname "$0")/.." && pwd)
PY=${S2A_PY:-$HOME/.s2arm/venv/bin/python3}
"$PY" -m unittest discover -s "$H/tests" -p cpatch_memw_test.py -v
