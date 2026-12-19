#!/usr/bin/env bash
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$(dirname "$0")/ndk_toolchain.sh"
ndk=$(s2a_ndk_resolve) || { echo "no NDK; interlock probe NOT RUN" >&2; exit 2; }
if [ -z "${S2A_PROBE_BUILD_ONLY:-}" ]; then   # S2A_PROBE_BUILD_ONLY=1：只用固定 NDK 编译链接、不找设备不推（门禁 android/test.sh 用，防源码烂掉没人知道）
    serial=${S2A_ADB:-$(adb devices | awk 'NR>1 && $2=="device" {print $1; exit}')}
    [ -n "$serial" ] || { echo "no adb device; probe NOT RUN" >&2; exit 2; }
fi
cc=$(s2a_ndk_clang "$ndk" 29) || { echo "no NDK clang; probe NOT RUN" >&2; exit 2; }
out=$(mktemp -d "${TMPDIR:-/tmp}/s2a-vk-interlock.XXXXXX")
trap 'rm -rf "$out"' EXIT
"$cc" -std=c11 -O2 -Wall -Wextra -Werror -Wno-missing-field-initializers -I "$repo/android/native/direct" \
    -o "$out/t" "$repo/android/tests/vk_interlock_probe.c" \
    "$repo/android/native/direct/vk_device.c" -lvulkan -llog -lm
[ -z "${S2A_PROBE_BUILD_ONLY:-}" ] || { echo "vk_interlock_probe: NDK 编译链接通过（只编不跑：S2A_PROBE_BUILD_ONLY）"; exit 0; }
adb -s "$serial" push "$out/t" /data/local/tmp/t >/dev/null
adb -s "$serial" shell chmod 755 /data/local/tmp/t
adb -s "$serial" shell /data/local/tmp/t
