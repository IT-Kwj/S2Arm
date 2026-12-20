#!/usr/bin/env bash
# tools/colima_up.sh 起虚拟机要脱开调用它的门禁步（12-19）：colima start 留下的常驻进程不能带运行标记 S2A_GATE2_RUN、
#   工作目录与 TMPDIR 不能在步的沙箱里——否则门禁执行器收尾把它当这一步的残留 SIGKILL，同时在用虚拟机的别的步中途失去 colima。
#   用假 colima：status 先报没在跑、list 有 default、start 起一个常驻 sleep 并记下它的环境 / 工作目录后返回
set -u
H=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/colima-detach.XXXXXX"); trap 'kill "$(cat "$T/pid" 2> /dev/null)" 2> /dev/null; rm -rf "$T"' EXIT
SB=$T/sandbox; mkdir -p "$SB/tmp" "$T/bin" "$T/home"
cat > "$T/bin/colima" <<'C'
#!/bin/bash
case $1 in
  status) [ -f "$FAKE/up" ];;
  list) printf 'PROFILE STATUS\ndefault Stopped\n';;
  start) ( exec sleep 30 ) & echo $! > "$FAKE/pid"
         { echo "RUN=${S2A_GATE2_RUN:-}"; echo "CWD=$(pwd -P)"; echo "TMPDIR=${TMPDIR:-}"; } > "$FAKE/env"; touch "$FAKE/up";;
esac
C
chmod +x "$T/bin/colima"
fail=0; ck() { if eval "$2"; then echo "✓ $1"; else echo "✗ $1"; fail=1; fi; }
( cd "$SB" && export FAKE=$T PATH="$T/bin:$PATH" COLIMA_HOME=$T/home S2A_GATE2_RUN=run123 TMPDIR=$SB/tmp
  source "$H/tools/colima_up.sh"; s2a_colima_up; echo "rc=$?" > "$T/rc" )
e=$(cat "$T/env" 2> /dev/null)
ck "起好（rc=$(cat $T/rc 2> /dev/null)）" '[ "$(cat $T/rc)" = rc=0 ]'
ck "常驻进程不带运行标记（实 $(grep ^RUN= <<< "$e")）" 'grep -qx "RUN=" <<< "$e"'
ck "常驻进程工作目录不在沙箱（实 $(grep ^CWD= <<< "$e")）" 'grep -q "^CWD=" <<< "$e" && ! grep -q "^CWD=$(cd "$SB" && pwd -P)" <<< "$e"'
ck "常驻进程 TMPDIR 不在沙箱（实 $(grep ^TMPDIR= <<< "$e")）" 'grep -q "^TMPDIR=" <<< "$e" && ! grep -q "^TMPDIR=$SB" <<< "$e"'
kill "$(cat "$T/pid" 2> /dev/null)" 2> /dev/null
[ $fail = 0 ] && echo "colima_up_detach：全过" || { echo "colima_up_detach：有不通"; exit 1; }
