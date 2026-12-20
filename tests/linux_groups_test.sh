#!/bin/bash
# Linux 组清单一致性（runtime/linux_groups.txt，12-20）：bash tests/linux_groups_test.sh
# 门禁覆盖：runtime/linux_groups.txt runtime/gate.sh runtime/tests/mk/*.mk runtime/build.mk Makefile */build.mk
# 清单是「哪些原生层单测组在 Linux 上跑」的唯一出处：Mac 步 NATIVE_GATE_PART=mac 跳过它们，Linux 步 NATIVE_GATE_PART=linux 只跑它们
#   （runtime/gate.sh）。两边步表都不抄组名，所以这里核清单本身：
#   ① 每行一组、组名合法、不重复；② 每组在 Linux 上有 native-test-<组> 目标（make -pn S2A_UNAME=Linux）；
#   ③ 每组在 Mac 上也有目标（make -pn S2A_UNAME=Darwin），Mac 步能按键跳过它（跳过的键对不上 = Mac 步红）
#   ④ 判法自己的对照：把一组只有 Mac 有的组、一个不存在的组、一个重复行塞进临时清单 → 三处都点名
# 期望值不跑被测实现：两边目标集合直接取 make 数据库（分片里判平台一律用 $(S2A_UNAME)，在哪台机器上模拟两边都一样）
set -u; H=$(cd "$(dirname "$0")/.." && pwd); cd "$H" || exit 1; bad=0
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
targets() { make -pn S2A_UNAME="$1" 2> /dev/null | grep -oE '^native-test-[a-z_0-9]+' | sed 's/^native-test-//' | sort -u; }
LIN=$(targets Linux); MAC=$(targets Darwin)
check() {   # check <清单文件>：打每一处不符，一行一处
  local f=$1 g; sed 's/#.*//' "$f" | tr -s ' \t' '\n' | grep -v '^$' | sort | uniq -d | sed 's/^/重复：/'
  sed 's/#.*//' "$f" | tr -s ' \t' '\n' | grep -v '^$' | sort -u | while read -r g; do
    [[ $g =~ ^[a-z_0-9]+$ ]] || { echo "组名不合法：$g"; continue; }
    grep -qx "$g" <<< "$LIN" || echo "Linux 上没有目标：$g"
    grep -qx "$g" <<< "$MAC" || echo "Mac 上没有目标（Mac 步跳不了）：$g"
  done
}
ck "两边目标集合取得到（Linux $(wc -l <<< "$LIN" | tr -d ' ') 组、Mac $(wc -l <<< "$MAC" | tr -d ' ') 组）" '[ "$(wc -l <<< "$LIN")" -gt 100 ] && [ "$(wc -l <<< "$MAC")" -gt 100 ]'
n=$(sed 's/#.*//' runtime/linux_groups.txt | tr -s ' \t' '\n' | grep -vc '^$')
o=$(check runtime/linux_groups.txt)
ck "① ② ③ runtime/linux_groups.txt $n 组：两边都有目标、不重复（不符 $(grep -c . <<< "$o") 处）" '[ -z "$o" ]'
[ -z "$o" ] || echo "$o" | head -20
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mac_only=$(comm -13 <(echo "$LIN") <(echo "$MAC") | head -1); some=$(sed 's/#.*//' runtime/linux_groups.txt | tr -s ' \t' '\n' | grep -v '^$' | head -1)
{ cat runtime/linux_groups.txt; echo "$mac_only"; echo "no_such_group_x"; echo "$some"; } > "$T/l.txt"
echo "【负对照开始】"
o=$(check "$T/l.txt"); echo "$o"
echo "【负对照结束】"
ck "④ 对照：只有 Mac 有的组 $mac_only 被点名" 'grep -qx "Linux 上没有目标：$mac_only" <<< "$o"'
ck "④ 对照：不存在的组两边都点名" 'grep -qx "Linux 上没有目标：no_such_group_x" <<< "$o" && grep -qx "Mac 上没有目标（Mac 步跳不了）：no_such_group_x" <<< "$o"'
ck "④ 对照：重复行被点名" 'grep -qx "重复：$some" <<< "$o"'
[ $bad = 0 ] && echo "期望 清单 $n 组两边都对得上、对照三处点名 → 全通" || echo "期望 清单两边都对得上、对照三处点名 → 有不通"
exit $bad
