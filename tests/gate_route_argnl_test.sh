#!/bin/bash
# 门禁只看：tools/gate_route.py
# 路由器参数带换行报红（12-21：zsh 里 F=$(git diff --name-only …); gate_route.py tests $F 不按行拆，几个改动文件成了一个参数，
#   原先安静地按一个不存在的文件算，只选出通配类单测，两条线各误判一次「改 pack/roots.sh 门禁选不上 roots_*」）。约 1 秒：bash tests/gate_route_argnl_test.sh
# 期望（手写）：合成仓库里 tests/a_test.sh 点名 tools/a.sh——
#   ① tests tools/a.sh → 退出 0、选出 tests/a_test.sh（正对照）
#   ② tests 带换行的一个参数 "tools/a.sh\ntools/b.sh" → 退出非 0、stderr 有「多个路径被当成一个参数」、stdout 什么都不选
#   ③ hooks / why 两种模式同样报红（检查在分模式之前）
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; bad=0
ck() { if [ "$2" = "$3" ]; then echo "通 $1：期望 $3 → 真结果 $2"; else echo "不通 $1：期望 $3 → 真结果 $2"; bad=1; fi; }
R=$T/r; mkdir -p $R/tools $R/tests; cd $R || exit 1; git init -q
cp "$H/tools/gate_route.py" tools/; printf '# 合成路由表\nios\truntime/\n' > tools/gate_route.tsv
echo 'echo a' > tools/a.sh; echo 'echo b' > tools/b.sh; printf '#!/bin/bash\nbash tools/a.sh\n' > tests/a_test.sh
git add -A; git -c user.email=t@t -c user.name=t commit -qm init
out=$(GATE_ROUTE_CACHE=0 python3 tools/gate_route.py tests tools/a.sh 2> "$T/e1"); rc=$?
ck "① 正对照：退出码" "$rc" 0
ck "① 正对照：选出 a_test" "$out" "tests/a_test.sh"
NL='tools/a.sh
tools/b.sh'
for m in tests hooks why; do
  out=$(GATE_ROUTE_CACHE=0 python3 tools/gate_route.py "$m" "$NL" 2> "$T/e2"); rc=$?
  ck "②③ ${m}：带换行参数退出非 0" "$([ $rc != 0 ] && echo 非0 || echo 0)" 非0
  ck "②③ ${m}：报红原因" "$(grep -c '多个路径被当成一个参数' "$T/e2")" 1
  ck "②③ ${m}：不选任何东西" "$out" ""
done
[ $bad = 0 ] && echo "路由器参数换行报红单测全过"; exit $bad
