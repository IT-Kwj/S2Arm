#!/bin/bash
# 门禁覆盖：tools/coldcheck.py pack/stage_inputs/equiv.tsv
# tools/coldcheck.py 冷改动判定单测（临时 git 仓库，约 1 秒）：bash tests/coldcheck_test.sh
# 期望按头注规则手写：抽取表「入」的文件改了 → 冷（退 10）；同一改动的新内容在 equiv.tsv 登记产物等价 → 不冷（退 0）、输出点名这个文件；
#   登记的是别的内容（sha 对不上）→ 照算冷（12-17 #3288：原先不认等价登记，登记了照报冷）
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); bad=0; PY=${S2A_PY:-python3}
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
g() { git -C $T/r -c user.email=t@t -c user.name=t "$@"; }
mkdir -p $T/r/graphics $T/r/translator $T/r/pack/stage_inputs $T/r/x
echo 'def xlate_fp(): return "fp1"' > $T/r/translator/dmsh_chain.py; echo g > $T/r/graphics/g
printf '入\tx/a.py\n' > $T/r/pack/stage_inputs/extract.tsv; echo 'v = 1' > $T/r/x/a.py
g init -q; g add -A; g commit -qm base; B=$(g rev-parse HEAD)
g checkout -qb br; echo 'v = 1  # 只加注释' > $T/r/x/a.py; g commit -qam edit
o=$("$PY" "$H/tools/coldcheck.py" $T/r $B br); r=$?
ck "入文件改了、没登记 → 冷（rc=${r}：${o}）" '[ $r = 10 ] && [[ "$o" == *"extract阶段键 x/a.py"* ]]'
h=$(shasum -a 256 < $T/r/x/a.py | cut -c1-16); old=$(g rev-parse $B:x/a.py)
printf '# 表头\nx/a.py\t%s\t%s\t%s\t单测\n' "$h" "$old" "$(git -C $T/r cat-file blob $old | shasum -a 256 | cut -c1-16)" > $T/r/pack/stage_inputs/equiv.tsv; g add -A; g commit -qm eq
o=$("$PY" "$H/tools/coldcheck.py" $T/r $B br); r=$?
ck "新内容登记了产物等价 → 不冷（rc=${r}：${o}）" '[ $r = 0 ] && [[ "$o" == *"登记产物等价、不算冷 1 个：x/a.py"* ]]'
echo 'v = 2' > $T/r/x/a.py; g commit -qam real
o=$("$PY" "$H/tools/coldcheck.py" $T/r $B br); r=$?
ck "又改了内容、登记的 sha 对不上 → 照算冷（rc=${r}：${o}）" '[ $r = 10 ] && [[ "$o" == *"extract阶段键 x/a.py"* ]]'
rm -rf $T
[ $bad = 0 ] && echo "coldcheck 单测：全通" || echo "coldcheck 单测：有不通"
exit $bad
