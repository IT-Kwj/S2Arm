#!/bin/bash
# 门禁覆盖：runtime/fix/match/0100A8E016236000.tsv pack/fn_match.py runtime/rewriter/rewriter.c
# 0100A8E016236000 初始化顺序修补表（#3410：BaseSystem 入队后 ExecuteAndWait）单测外壳：python3 tests/fix_init_order_test.py（合成 NSO + unicorn 重放，不带游戏原件）
set -u
cd "$(dirname "$0")/.." || exit 1
REW=${REW:-$(python3 pack/rewriter.py c-path 2>/dev/null | tail -1)}; [ -x "$REW" ] || { echo "不通 取不到 C 改写器（python3 pack/rewriter.py c-path）"; exit 1; }
export REW
exec "${S2A_PY:-python3}" -B tests/fix_init_order_test.py
