#!/bin/bash
# 门禁覆盖：pack/nx_unpack/*
# unpack.tsv 的 name / name_zh 取法（nx_unpack Names，App 内出包与 Mac 解包同一份）：#3309 一款只填了日文槽（ApplicationTitle[2]）的合集，
#   原先只看 0 / 14 / 13 三格，两项全空，游戏库把名字显示成程序号。
# 夹具自造：0x4000 字节未压缩 control.nacp，只在指定语言格（每格 0x300 字节、名字在前 0x200）写名字；期望按规则手写：
#   name = 美式英语(0)，没有就同 name_zh；name_zh = 简中(14) → 繁中(13) → 美式英语 → 第一个非空语言；全空 → 两项空
set -u
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/.." && pwd)
OUT=$ROOT/build/nacp_names_test; rm -rf "$OUT"; mkdir -p "$OUT"
env S2A_DOTNET_TIMEOUT_S=500 dotnet build "$ROOT/pack/nx_unpack/nx_unpack.csproj" -c Release --artifacts-path "$OUT/art" -v quiet -nologo > "$OUT/build.log" 2>&1 || { tail -20 "$OUT/build.log"; echo "不通 nx_unpack 编不过"; exit 1; }
B=$(find "$OUT/art/bin" -name nx_unpack.dll | head -1); [ -n "$B" ] || { echo "不通 没找到 nx_unpack.dll"; exit 1; }
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
bad=0
ck() { if [ "$2" = "$3" ]; then echo "通 $1"; else echo "不通 $1：期望「$2」→ 真结果「$3」"; bad=1; fi; }
# mk <文件> <语言号=名字>...
mk() { python3 - "$@" <<'PY'
import sys
b = bytearray(0x4000)
for kv in sys.argv[2:]:
    i, n = kv.split('=', 1); e = n.encode(); o = int(i) * 0x300; b[o:o + len(e)] = e
open(sys.argv[1], 'wb').write(bytes(b))
PY
}
names() { dotnet "$B" --nacp-names "$1" 2> /dev/null | tr '\n' '|'; }
mk "$T/ja.nacp" "2=ニホンゴ ONLY"
ck "只有日文槽（#3309）→ 两项都取它" "name	ニホンゴ ONLY|name_zh	ニホンゴ ONLY|" "$(names "$T/ja.nacp")"
mk "$T/enzh.nacp" "0=Big Gold" "14=大金" "13=大金繁" "2=ビッグ"
ck "英 + 简中 + 繁中 → name 英、name_zh 简中" "name	Big Gold|name_zh	大金|" "$(names "$T/enzh.nacp")"
mk "$T/tw.nacp" "13=大金繁" "2=ビッグ"
ck "只有繁中 + 日文 → 两项都取繁中" "name	大金繁|name_zh	大金繁|" "$(names "$T/tw.nacp")"
mk "$T/en.nacp" "0=Big Gold" "2=ビッグ"
ck "只有英 + 日文 → 两项都取英" "name	Big Gold|name_zh	Big Gold|" "$(names "$T/en.nacp")"
mk "$T/none.nacp"
ck "全空 → 两项空" "name	|name_zh	|" "$(names "$T/none.nacp")"
# 解包路径用的就是这个函数（不另写一套）
ck "解包写 unpack.tsv 前经 Names 取名" "1" "$(grep -c '(name, nameZh) = Names(nacp)' "$ROOT/pack/nx_unpack/Program.cs")"
[ $bad = 0 ] && echo "nacp_names 单测全过" || { echo "nacp_names 单测有不通"; exit 1; }
