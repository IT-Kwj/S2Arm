#!/usr/bin/env bash
# 安卓 H.264 解码（libavc + 生产 s2a_avc.c 垫片）离线真库套件：android/codecs/tests/run.py 普通档（逐 AU 哈希 + 3 个变异体必拒）
#   与 --sanitize-shim 档（垫片/驱动 ASan+UBSan，含 P0 PPS-only 回归）各跑一遍。套件要 ARM64：本机 aarch64 就本机跑；
#   否则用 S2A_ARM64_ROOT 指的 arm64 根目录（debootstrap + qemu-user binfmt 透明执行）bind 挂仓库进去 chroot 重入。
#   qemu 路径不查泄漏（见下），本机 aarch64 路径照查。源码包不联网：取 codecs/build.sh 固定 avc_content_sha 的缓存包（codec_source_path），缺就退 75。
#   期望：rc 0；两档各有「PASS vectors」/「PASS asan-pps-update」，普通档 3 行「PASS rejected mutation」。
# 门禁输入：android/codecs/s2a_avc.c android/codecs/avc_source.py android/codecs/build.sh android/codecs/cache.sh
# 门禁输入：android/codecs/tests/run.py android/codecs/tests/native_test.py android/codecs/tests/asan_test.c
# 门禁输入：android/codecs/tests/pps_update_test.c android/codecs/tests/sanitizer_report.py android/codecs/tests/vectors
# 门禁输入：tests/avc_codec_test.sh
set -u
H=$(cd "$(dirname "$0")/.." && pwd)
sha=$(sed -n 's/^avc_content_sha=\([0-9a-f]\{64\}\)$/\1/p' "$H/android/codecs/build.sh")
archive="${S2A_BUILD_CACHE:-$HOME/.cache/s2arm-build}/codecs/sources/$sha.tar.gz"
[ -n "$sha" ] && [ -f "$archive" ] || { echo "环境未就绪：缺 libavc 源码包 ${archive}（按 android/codecs/build.sh 固定 SHA 预置，门禁不联网）"; exit 75; }

suite() {   # <在根里看到的仓库路径> <源码包> <输出根> <C 编译器>：两档各一遍
    python3 "$1/android/codecs/tests/run.py" --archive "$2" --out "$3/plain" --cc "$4" &&
    python3 "$1/android/codecs/tests/run.py" --archive "$2" --out "$3/asan" --cc "$4" --sanitize-shim ||
    { for f in "$3"/*/*.log; do echo "--- ${f}（末 20 行）"; tail -20 "$f"; done; return 1; }
}
case $(uname -m) in aarch64|arm64)
    for t in cmake clang; do command -v $t > /dev/null || { echo "环境未就绪：缺 $t"; exit 75; }; done
    out=$(mktemp -d "${TMPDIR:-/tmp}/s2a-avc-XXXXXX") || { echo '【红】建不出输出目录'; exit 1; }
    trap 'rm -rf "$out"' EXIT
    suite "$H" "$archive" "$out" clang; exit $? ;;
esac
R=${S2A_ARM64_ROOT:-}
[ -n "$R" ] && [ -x "$R/usr/bin/python3" ] || { echo "环境未就绪：缺 aarch64 执行环境（本机 $(uname -m)，S2A_ARM64_ROOT=「${R:-未设}」）"; exit 75; }
for t in cmake gcc python3; do [ -x "$R/usr/bin/$t" ] || { echo "环境未就绪：缺 aarch64 执行环境里的 ${t}（$R/usr/bin/${t}）"; exit 75; }; done
[ "$(id -u)" = 0 ] || { echo '环境未就绪：缺 root（挂载与 chroot 要 root）'; exit 75; }
command -v unshare > /dev/null || { echo '环境未就绪：缺 unshare（util-linux）'; exit 75; }
work=$(mktemp -d "$R/tmp/s2a-avc-XXXXXX") || { echo '【红】建不出输出目录'; exit 1; }
trap 'rm -rf "$work"' EXIT
mkdir "$work/src"; cp "$archive" "$work/libavc.tar.gz"
in=${work#"$R"}
# 挂载全在 unshare 出的私有挂载命名空间里做：进程一退挂载自动消失，不在共享根上留 /proc 或仓库挂载，并发两局互不卸对方的。
# 根里必须有 /proc：ASan 在 libc 初始化前读 /proc/self/environ 取 ASAN_OPTIONS，没挂 /proc 选项全被忽略。
# qemu-user 下 LeakSanitizer 起不来（同 ptrace 下，致命错误退 1），只关泄漏检测；越界 / 释放后用仍由 ASan 判
#   （12-09 实测：根里挂上 /proc 后，带线程的探针 detect_leaks=0 正常退 0，越界照样报 heap-buffer-overflow）
unshare --mount --propagation private /bin/bash -c '
    mount -t proc proc "$1/proc" && mount --bind -o ro "$2" "$3/src" || { echo "【红】私有命名空间里挂不上 /proc 或仓库"; exit 1; }
    exec chroot "$1" /usr/bin/env -i PATH=/usr/bin:/bin HOME=/root LANG=C.UTF-8 ASAN_OPTIONS=detect_leaks=0 /bin/bash -c "$4"
' _ "$R" "$H" "$work" "$(declare -f suite); suite '$in/src' '$in/libavc.tar.gz' '$in/out' gcc"
