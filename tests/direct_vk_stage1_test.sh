#!/usr/bin/env bash
# 直连 Vulkan 第一阶段探针（android/native/direct-vk-tests/run.py）的离线构建段：固定 NDK 29 把真 entry.S / xstack.c /
#   Bionic TSD 链进 22 个探针与变异体、核 Vulkan 签名表与源文件摘要，不上设备（不传 --device-file，真机执行段手动跑）。
#   生产给 entry.S 等加外部符号而探针没跟上时在这里红（12-09 前 run.py 整文件「门禁手动」，xstack-probe 自 v0.1.0 起编不过没人发现）。
#   期望：rc 0、末行「PASS stage1 compile/signatures; device NOT RUN」。缺固定 NDK 29 退 75（环境未就绪），不在门禁里装 NDK
# 门禁输入：android/native/direct* android/native/wsi_lease* android/native/tsd.c android/native/tsd.h android/native/plat_android.c
# 门禁输入：android/native/vk_loader_shim* android/native/runtime/fault/elf_host.c android/tools/ndk_toolchain.sh
# 门禁输入：runtime/src/xstack.c runtime/src/entry.S runtime/src/s2a_sha256.c runtime/include platform/plat_asm.h graphics/nvn/gfx/nvn/hle_nvn.c
# 门禁输入：tests/direct_vk_stage1_test.sh
set -u
H=$(cd "$(dirname "$0")/.." && pwd)
ndk=$(. "$H/android/tools/ndk_toolchain.sh" && s2a_ndk_resolve 2> /dev/null) || ndk=
case "$ndk" in */29.0.14206865) ;; *) echo "环境未就绪：缺固定 NDK 29.0.14206865（android/tools/ndk_toolchain.sh 解析到「${ndk:-无}」）"; exit 75 ;; esac
out=$(mktemp -d "${TMPDIR:-/tmp}/s2a-direct-vk-stage1-XXXXXX") || { echo '【红】建不出输出目录'; exit 1; }
trap 'rm -rf "$out"' EXIT
python3 "$H/android/native/direct-vk-tests/run.py" --ndk "$ndk" --out "$out/build"
