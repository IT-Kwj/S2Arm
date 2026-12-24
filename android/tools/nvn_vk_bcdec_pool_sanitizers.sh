#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# ASan and TSan run the real pool logic with driver API doubles.
set -euo pipefail
cd "$(dirname "$0")/../.."
. android/tools/ndk_toolchain.sh
ndk=$(s2a_ndk_resolve)
tag=$(s2a_ndk_prebuilt_tag "$ndk")
headers="$ndk/toolchains/llvm/prebuilt/$tag/sysroot/usr/include"
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
cp -R "$headers/vulkan" "$headers/vk_video" "$out/"
strip=-Wl,--gc-sections
if [ "$(uname -s)" = Darwin ]; then strip=-Wl,-dead_strip; fi
# Linux 上关掉这一个进程的地址随机化再跑：mmap_rnd_bits 调高的内核（WSL2 / Ubuntu 24.04 为 32）上 gcc 的 TSan 影子内存映射会撞上，
# 起进程就 FATAL「unexpected memory mapping」，而且时好时坏（探针过了不代表正式跑过）；只改本进程，不动系统设置
norand=(); [ "$(uname -s)" = Linux ] && command -v setarch > /dev/null && norand=(setarch "$(uname -m)" -R)
for sanitizer in address thread; do
    "${CC:-cc}" -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -ffunction-sections "$strip" \
        -fsanitize="$sanitizer" -fno-omit-frame-pointer -I "$out" -I android/native/nvn -I android/native/direct \
        android/tests/vk/t_bc_desc_pool_threads.c -pthread -o "$out/test"
    echo "BC freelist sanitizer=$sanitizer"
    run=(); [ "$sanitizer" = thread ] && run=(${norand[@]+"${norand[@]}"})
    ASAN_OPTIONS=halt_on_error=1 TSAN_OPTIONS=halt_on_error=1 ${run[@]+"${run[@]}"} "$out/test"
done
