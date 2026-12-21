#!/bin/bash
# 进程池套接字目录单测（tools/pool_workers._socket_dir_ready，约 10 秒）：bash tests/pool_socket_dir_test.sh
# 背景：12-21 Linux 出安卓包，工作盘是 WSL 的 /mnt/<盘>（DrvFs）。出包把 TMPDIR 指到工作盘，multiprocessing 的监听套接字也跟着落在那里，
#   bind 报「Operation not supported」→ 抽取着色器的进程池起不来、直连库 0 支（不拦出包，门禁看不出）。exFAT / FAT 盘同样放不了套接字文件。
# 做法：现建一个 20 MB exFAT 镜像挂上（真文件系统，bind 真报 ENOTSUP），TMPDIR 指到它，每个用例新起一个 Python 进程，用 forkserver 起 2 路进程池
#   （Linux 缺省就是它；macOS 缺省 spawn 不走套接字，这里显式指定）。期望按规则手写：
#   ① 负对照：不经 process_pool_size 直接起池 → 起不来，报 errno 45 / 95（不支持）——证明这个盘真复现得出
#   ② 经 process_pool_size 再起池 → 2 个任务都跑完；套接字目录（multiprocessing.util.get_temp_dir）在 /tmp 下、不在 exFAT 上；
#      tempfile.gettempdir() 仍是 exFAT 上那个目录（大临时文件照旧落工作盘）
#   ③ TMPDIR 在能放套接字的盘上（/tmp 下的短路径；路径太长时 Python 自己就退回 /tmp，测不出「不挪」）：套接字目录照旧在 TMPDIR 下，不挪
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); S=$(mktemp -d /tmp/s2a_ok.XXXXXX); bad=0; MNT=
[ "$(uname -s)" = Darwin ] && command -v hdiutil > /dev/null || { echo "pool_socket_dir：要 macOS 的 hdiutil 现建 exFAT 卷，本机 $(uname -s) 没跑（环境未就绪）"; exit 75; }
trap '[ -n "$MNT" ] && hdiutil detach -quiet -force "$MNT"; rm -rf "$T" "$S"' EXIT
hdiutil create -quiet -size 20m -fs ExFAT -volname s2a_nosock "$T/x.dmg" && MNT=$(hdiutil attach -nobrowse -noverify "$T/x.dmg" | awk -F'\t' '/s2a_nosock/ {print $NF}')
[ -d "$MNT" ] || { echo "不通 建不了 exFAT 卷（hdiutil）"; exit 1; }
mkdir -p "$MNT/tmp"
ck() { if [ "$2" = "$3" ]; then echo "通 $1：期望 $2 → 真结果 $3"; else echo "不通 $1：期望 $2 → 真结果 $3"; bad=1; fi; }

# 子进程：$1 = 经不经 process_pool_size（1 / 0）、$2 = TMPDIR；打一行「池 <结果> 套接字目录 <路径> 临时目录 <路径>」
cat > "$T/pool.py" <<'PY'   # 写成文件：forkserver / spawn 的工作进程要按文件重新载入 __main__，从标准输入读的脚本载不了
import concurrent.futures as cf, multiprocessing as mp, multiprocessing.util as mu, os, sys, tempfile
if __name__ == '__main__':
    if sys.argv[1] == '1':
        import pool_workers; pool_workers.process_pool_size(2)
    try:
        with cf.ProcessPoolExecutor(2, mp_context=mp.get_context('forkserver')) as ex: r = sorted(ex.map(abs, [-1, -2]))
        res = '跑完' if r == [1, 2] else f'结果不对 {r}'
    except OSError as e:
        res = f'起不来 errno {e.errno}'
    print(f'池 {res} 套接字目录 {os.path.realpath(mu.get_temp_dir())} 临时目录 {os.path.realpath(tempfile.gettempdir())}')
PY
run() {   # 结果看最后一行（池跑没跑完写在行里）；Python 自己异常退出时最后一行是报错原话，同样判不通
  TMPDIR=$2 PYTHONPATH="$H/tools" python3 "$T/pool.py" "$1" > "$T/out" 2>&1
  tail -1 "$T/out"
}
X=$(cd "$MNT/tmp" && pwd -P); OK=$(cd "$S" && pwd -P); SYS=$(cd /tmp && pwd -P)

echo "【负对照开始】① 不经 process_pool_size：池起不来是按设计的"
o=$(run 0 "$MNT/tmp"); echo "  ① $o"
echo "【负对照结束】"
case "$o" in "池 起不来 errno 45 "*|"池 起不来 errno 95 "*) r=起不来·不支持;; *) r="$o";; esac
ck "① 负对照：exFAT 上不经 process_pool_size 起池" 起不来·不支持 "$r"

o=$(run 1 "$MNT/tmp"); echo "  ② $o"
s=${o#*套接字目录 }; s=${s%% 临时目录*}; t=${o##*临时目录 }
ck "② exFAT 上经 process_pool_size 起池" 跑完 "$(echo "$o" | awk '{print $2}')"
ck "② 套接字目录在系统临时目录下" "$SYS" "$(dirname "$s")"
ck "② TMPDIR 不动（大文件仍落工作盘）" "$X" "$t"

o=$(run 1 "$S"); echo "  ③ $o"
s=${o#*套接字目录 }; s=${s%% 临时目录*}
ck "③ 能放套接字的盘：池跑完" 跑完 "$(echo "$o" | awk '{print $2}')"
ck "③ 套接字目录照旧在 TMPDIR 下" "$OK" "$(dirname "$s")"
exit $bad
