#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
#
# 安卓版 Linux 发版目录（与 Windows 共用的启动器，只出安卓包；launchers/linux/bundle_linux.py）在低 glibc 容器里组装，打成一个 tar.zst：
#   launchers/linux/build_android_dir.sh <输出.tar.zst> --engine <目录> --tzdata <目录> --fonts <目录> --python <根>
#   --engine   含 identity.json 的目录（同一版通用安卓 App 的编译器身份；发版时取自同版 Windows 包里的 Engine/Binaries/Android/engine/）
#   --tzdata   make_tzdata.sh --bundle-to 的目录（含 output/）   --fonts   7 份 .bfttf
#   --python   可搬 Python 3.12 安装根（已装 launchers/macos/requirements-runtime.txt）
#   随包 zstd：同 build_portable.sh 在 Alpine/musl 里静态编钉版 1.5.7（apt 版动态链宿主 glibc，老发行版跑不了）
# 为什么在容器里：NativeAOT 启动器与预编件在 ubuntu-24.04 上编会要 glibc 2.38+，almalinux:9（2.34）编的老发行版也能跑（同 build_portable.sh）。
# 容器直接挂本仓库（bundle_linux 要 git ls-files / tag 算快照与版本号），容器里 root 写的 build/、obj/ 结束时交还调用者。
# 环境变量：S2A_BUILD_IMAGE（缺省 almalinux:9）、S2A_BUILD_CACHE（下载与 .NET SDK 缓存根）、S2A_DNF_MIRROR（可选换 dnf 源）。
set -euo pipefail

# S2A_ROOT：要组装的仓库树（缺省本脚本所在的树）。发版 CI 检出的发版提交可能还没有本脚本，从 workflow 所在提交取出后指回检出的树
ROOT=${S2A_ROOT:-$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)}
OUT_TAR=${1:?用法：build_android_dir.sh <输出.tar.zst> --engine … --tzdata … --fonts … --python …}; shift
ENGINE= TZ= FONTS= PY=
while [ $# -gt 0 ]; do
    case $1 in
        --engine) ENGINE=$2;; --tzdata) TZ=$2;; --fonts) FONTS=$2;; --python) PY=$2;;
        *) echo "【红】不认识的参数 $1"; exit 2;;
    esac
    shift 2
done
for v in ENGINE TZ FONTS PY; do [ -e "${!v:-/nonexistent}" ] || { echo "【红】--$(tr A-Z a-z <<< "$v") 缺或不存在：${!v:-（没给）}"; exit 2; }; done
[ -f "$ENGINE/identity.json" ] || { echo "【红】$ENGINE 里没有 identity.json"; exit 2; }
IMAGE=${S2A_BUILD_IMAGE:-almalinux:9}
CACHE=$(realpath -m "${S2A_BUILD_CACHE:-$HOME/.cache/s2arm-build}"); mkdir -p "$CACHE/sources" "$CACHE/dnf"
W=$ROOT/build/linux/android-dir; UID_=$(id -u); GID_=$(id -g)
say() { echo "[android-dir] $*"; }
give_back() { docker run --rm -v "$ROOT:/r" alpine:3 sh -c "chown -R ${UID_}:${GID_} /r/build /r/launchers /r/android /r/graphics /r/runtime /r/translator /r/services 2>/dev/null" > /dev/null 2>&1 || true; }
trap give_back EXIT
give_back; rm -rf "$W"; mkdir -p "$W/in"
cp -a "$ENGINE" "$W/in/engine"; cp -a "$TZ" "$W/in/tzdata"; cp -a "$FONTS" "$W/in/fonts"; cp -a "$PY" "$W/in/python"
ZSTD_WANT=1.5.7; ZSTD_SHA256=eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3   # 同 build_portable.sh / runtime_sources.py 的钉值
export S2A_BUILD_CACHE=$CACHE; . "$ROOT/android/tools/fetch_source.sh"
s2a_source_fetch "zstd-$ZSTD_WANT.tar.gz" "https://github.com/facebook/zstd/releases/download/v$ZSTD_WANT/zstd-$ZSTD_WANT.tar.gz" "$ZSTD_SHA256" > /dev/null
docker run --rm -v "$W/in:/out" -v "$CACHE/sources:/cache/sources:ro" -e ZSTD_WANT="$ZSTD_WANT" -e ZSTD_SRC="/cache/sources/$ZSTD_SHA256/zstd-$ZSTD_WANT.tar.gz" alpine:3 sh -c '
set -eu
apk add -q --no-cache build-base
tar xzf "$ZSTD_SRC" -C /tmp
make -C "/tmp/zstd-$ZSTD_WANT/programs" -j"$(nproc)" zstd LDFLAGS=-static > /dev/null 2>&1 || make -C "/tmp/zstd-$ZSTD_WANT/programs" -j"$(nproc)" zstd MOREFLAGS=-static > /dev/null
mkdir -p /out/zstd-bin && install -m 755 "/tmp/zstd-$ZSTD_WANT/programs/zstd" /out/zstd-bin/zstd && install -m 644 "/tmp/zstd-$ZSTD_WANT/LICENSE" /out/zstd-bin/LICENSE
' < /dev/null
# 改写器固定依赖（Capstone / LZ4，钉版源码）：在宿主准备进 build/rewriter-deps，容器里 pack/rewriter.py dependency_dir() 找得到
[ -d "$ROOT/build/rewriter-deps" ] || python3 "$ROOT/runtime/rewriter/prepare_deps.py" "$ROOT/build/rewriter-deps"
say "构建镜像 ${IMAGE}；仓库 $(git -C "$ROOT" rev-parse --short=9 HEAD)，版本 $(git -C "$ROOT" tag --list 'v*' --sort=-v:refname | head -1)"
docker run --rm -v "$ROOT:$ROOT" -w "$ROOT" -v "$CACHE/sources:/cache/sources" -v "$CACHE/dnf:/var/cache/dnf" -e S2A_BUILD_CACHE=/cache \
    -e W="$W" -e S2A_ANDROID_ENGINE_DIR="$W/in/engine" -e S2A_ONPHONE_STAGE_KEY -e S2A_DNF_MIRROR "$IMAGE" bash -lc '
set -euo pipefail
trap "echo \"[android-dir] 【红】失败：行 \$LINENO\"" ERR
grep -q "^keepcache=" /etc/dnf/dnf.conf || echo "keepcache=1" >> /etc/dnf/dnf.conf
if [ -n "${S2A_DNF_MIRROR:-}" ]; then
    sed -i -E "s|^mirrorlist=|#mirrorlist=|; s|^# baseurl=https://repo.almalinux.org/almalinux/|baseurl=${S2A_DNF_MIRROR%/}/|" /etc/yum.repos.d/almalinux-*.repo
fi
for pkg in python3.12 git tar xz bzip2 patch which findutils diffutils ca-certificates \
           clang clang-libs gcc gcc-c++ make cmake zlib-devel libicu-devel krb5-devel openssl-devel; do
    dnf -q install -y --setopt=install_weak_deps=False "$pkg" > /dev/null || { echo "[android-dir] 【红】装不上 $pkg"; exit 1; }
done
dnf -q install -y ninja-build > /dev/null 2>&1 || dnf -q install -y ninja > /dev/null 2>&1 || true
git config --global --add safe.directory "*"
python3.12 launchers/linux/bundle_linux.py "$W/S2Arm" --tzdata "$W/in/tzdata" --fonts "$W/in/fonts" --python "$W/in/python" --zstd "$W/in/zstd-bin/zstd"
' < /dev/null
give_back
[ -x "$W/S2Arm/S2Arm" ] && [ -f "$W/S2Arm/Engine/engine.json" ] || { echo "【红】组装完没有 S2Arm/S2Arm 或 Engine/engine.json"; exit 1; }
mkdir -p "$(dirname "$OUT_TAR")"; rm -f "$OUT_TAR"
tar -C "$W" -cf - S2Arm | zstd -q -19 -T0 -o "$OUT_TAR"
say "🟢 $(du -h "$OUT_TAR" | cut -f1) → $OUT_TAR"
