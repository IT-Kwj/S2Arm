#!/bin/bash
# 门禁覆盖：pack/stage_keys.sh pack/stage_*.sh
# pack/stage_keys.sh（只算各阶段键）单测：bash tests/stage_keys_cli_test.sh（临时目录，约 1 秒）
# 夹具：把仓库里现有的每个 pack/stage_<名>.sh 都换成同名替身（只往 S2A_STAGE_KEYS 记「<名><TAB>k-<名>」，sysdata 记 real），再跑真的 stage_keys.sh。
#   期望按规则手写：① 退 0，抽取、直连两行都打出来（12-17：原先调仓库里从来没有的 stage_shaders.sh，这两行一直缺，错误被吞）；
#   ② 它要跑的阶段脚本全在仓库里——替身照仓库现有文件名造，表里写了不存在的名字就退 1、红行点名；
#   ③ 负对照：删掉直连替身 → 退 1、红行点名 pack/stage_direct.sh
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); bad=0
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
mkdir -p "$T/pack" "$T/root"; cp "$H/pack/stage_keys.sh" "$T/pack/"
for f in "$H"/pack/stage_*.sh; do
  n=$(basename "$f" .sh); n=${n#stage_}; [ "$n" = keys ] && continue
  v=k-$n; [ "$n" = sysdata ] && v=real
  printf '#!/bin/bash\nprintf "%%s\\t%%s\\n" %s %s >> "$S2A_STAGE_KEYS"\n' "$n" "$v" > "$T/pack/stage_$n.sh"
done
o=$(bash "$T/pack/stage_keys.sh" g "$T/root" 2>&1); r=$?
ck "① 退 0（rc=${r}），抽取 / 直连两行都在（实得阶段：$(printf '%s\n' "$o" | cut -f1 | tr '\n' ' ')）" '[ $r = 0 ] && printf "%s\n" "$o" | grep -q "^extract	k-extract	" && printf "%s\n" "$o" | grep -q "^direct	k-direct	"'
ck "② 要跑的阶段脚本全在仓库里（没有「没有阶段脚本」红行）" '! printf "%s\n" "$o" | grep -q "没有阶段脚本"'
echo '【负对照开始】'
rm "$T/pack/stage_direct.sh"; o=$(bash "$T/pack/stage_keys.sh" g "$T/root" 2>&1); r=$?
echo '【负对照结束】'
ck "③ 负对照：直连阶段脚本缺了 → 退 1（rc=${r}）、红行点名（${o}）" '[ $r = 1 ] && [[ "$o" == *"没有阶段脚本 pack/stage_direct.sh"* ]]'
rm -rf "$T"
[ $bad = 0 ] && echo "stage_keys_cli 单测：全通" || echo "stage_keys_cli 单测：有不通"
exit $bad
