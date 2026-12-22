#!/bin/bash
# 门禁覆盖：graphics/tools/direct/extract.py graphics/nvn/tools/romfs_list.py tools/redact.py
# 直连抽取出错 / 0 支时诊断要带得出原因（#3315：玩家诊断里那行成了「直连抽取失败（<路径>」，路径后面的错误原文被脱敏连带吃掉；split.log、文件普查都没有）：
#   bash tests/extract_gap_diag_test.sh（桩抽取器，约 2 秒）。桩 Python 只把 romfs_list.py 交给真解释器，其余抽取器按桩行为退出。期望手写：
#   ① 直连抽取（shader_split）打「[RED] <RomFS 绝对路径>/a.bin: container left out (bad magic)」退 1 → extract.py 退 4；红行括号里是
#      「<产物根>/romfs/a.bin: container left out (bad magic)」（产物根换成占位、游戏里的相对路径与错误原文照留）；
#      把产物根换成一个/private/var/ 下（带空格）的路径后过一遍诊断脱敏（tools/redact.py），「container left out (bad magic)」还在
#   ② 抽取目录里有 romfs_census.log：「## romfs」段、普通文件 2 个 9 字节（a.bin 5 字节 BNSH0、b.pak 4 字节 PAK!），不含文件名
#   ③ shader_split 退 0 但一支没抽到 → 退 3、红行「游戏文件里没有认得出的着色器容器」，同样写出 romfs_census.log
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; bad=0
mkdir -p "$T/root/romfs" "$T/root/exefs"; : > "$T/root/exefs/main"; printf 'BNSH0' > "$T/root/romfs/a.bin"; printf 'PAK!' > "$T/root/romfs/b.pak"
cat > "$T/py" <<'STUB'
#!/bin/bash
for a in "$@"; do case $a in */romfs_list.py) exec python3 "$@";; esac; done
for a in "$@"; do case $a in @*roms.lst) R=$(head -1 "${a#@}");; esac; done
for a in "$@"; do case $a in
  */nxsh_extract.py) exit 0;;
  */glslc_offline.py) echo "GLSLC 离线编：不需要"; exit 0;;
  */shader_split.py) if [ "$SPLIT" = red ]; then echo "[RED] $R/a.bin: container left out (bad magic)"; exit 1; fi; exit 0;;
esac; done
exit 0
STUB
chmod +x "$T/py"
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
run() { rm -rf "$T/x"; env SPLIT=$1 S2A_PYTHON="$T/py" S2A_ROMFS_WALK=off J=2 python3 "$H/graphics/tools/direct/extract.py" "$T/root" "$T/x" > "$T/log" 2>&1; echo $?; }
rc=$(run red); line=$(grep '🔴' "$T/log" | head -1); why=${line#*直连抽取失败（}; why=${why%%；*}
red=$(printf '%s' "$line" | sed "s#$T/root#/private/var/Game Disk/Sample Game 1#g" | python3 -c 'import sys; sys.path.insert(0, sys.argv[1]); import redact; print(redact.redact_text(sys.stdin.read(), key_values=frozenset()))' "$H/tools")
ck "① 工具出错退 4（真 ${rc}），括号里「${why}」，脱敏后「${red}」" \
  '[ "$rc" = 4 ] && [ "$why" = "<产物根>/romfs/a.bin: container left out (bad magic)" ] && printf "%s" "$red" | grep -q "container left out (bad magic)"'
cen=$(cat "$T/x/romfs_census.log" 2>/dev/null)
ck "② 普查写出（$(printf '%s' "$cen" | head -2 | tr '\n' ' ')），不含文件名" \
  'printf "%s" "$cen" | grep -qx "## romfs" && printf "%s" "$cen" | grep -qx "# 普通文件 2 个、9 字节" && ! printf "%s" "$cen" | grep -q "a.bin\|b.pak"'
rc=$(run empty)
ck "③ 0 支退 3（真 ${rc}）、红行写缺口、普查写出" \
  '[ "$rc" = 3 ] && grep -q "🔴 直连库失败：直连抽取 0 支着色器（缺口：游戏文件里没有认得出的着色器容器" "$T/log" && grep -qx "# 普通文件 2 个、9 字节" "$T/x/romfs_census.log"'
[ $bad = 0 ] && echo "🟢 extract_gap_diag_test 全通" || { echo "🔴 extract_gap_diag_test 有不通"; exit 1; }
