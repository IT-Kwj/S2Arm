#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/run.sh 默认档按 standalone/*.sh 通配逐个执行。
set -euo pipefail
repo=$(cd "$(dirname "$0")/../../../.." && pwd)
out="$repo/build/vk-buf-pre"
mkdir -p "$out"
: "${S2A_LAVAPIPE_ICD:?lavapipe required}"
: "${S2A_VK_LAYER_DIR:?validation required}"
vk_headers="$repo/build/c883-ndk"
if [ ! -f "$vk_headers/vulkan/vulkan_core.h" ]; then
    . "$repo/android/tools/ndk_toolchain.sh"
    ndk=$(s2a_ndk_resolve)
    sysinc="$ndk/toolchains/llvm/prebuilt/$(s2a_ndk_prebuilt_tag "$ndk")/sysroot/usr/include"
    # 只摆 Vulkan 两个头目录（同 run.sh 的 build/c883-ndk）：整个 sysroot 放进 -I 会让宿主 cc 读到 bionic 的
    # stdio.h / string.h（clang 专用语法），单跑本夹具或变异用例先于 run.sh 跑时整批编不过
    vk_headers="$out/ndk-vk"
    mkdir -p "$vk_headers"
    cp -R "$sysinc/vulkan" "$sysinc/vk_video" "$vk_headers/"
fi
inc=(-I "$vk_headers")
for d in android/tests/vkhost android/tests/vk graphics/nvn graphics/nvn/replay graphics/nvn/gfx/nvn graphics/nvn/gfx/nvn/include graphics/nvn/gfx/tex android/native android/native/nvn android/native/direct runtime/include; do
    inc+=(-I "$repo/$d")
done
src=("$repo/android/tests/vk/t_buf_pre.c")
for f in graphics/nvn/replay/rp_buf.c graphics/nvn/replay/nvn_unimpl.c android/native/nvn/nvn_pipe_flight.c android/native/nvn/nvn_vk_pipe_once.c android/native/direct/vk_device.c android/native/direct/gs_path.c android/native/capprobe/capprobe_host.c android/native/nvn/nvn_vk_format.c graphics/nvn/gfx/nvn/nvn_fmt_expand.c android/native/nvn/nvn_vk_bcdec.c android/native/nvn/nvn_vk_driver_cache.c runtime/src/s2a_sha256.c; do
    src+=("$repo/$f")
done
cc -D_POSIX_C_SOURCE=200809L -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -ffunction-sections -fdata-sections -DS2A_ANDROID_VK_BACKEND_NVN_VK=1 -DS2A_BUF_PRE_TEST "${inc[@]}" "${src[@]}" \
    "${S2A_BUF_PRE_BACKEND:-$repo/android/native/nvn/backend_vulkan.c}" \
    -Wl,--gc-sections -Wl,--wrap=vkAllocateMemory,--wrap=vkFreeMemory,--wrap=vkBindBufferMemory,--wrap=vkMapMemory,--wrap=fopen,--wrap=clock_gettime,--wrap=fsync -lvulkan -lpthread -lm -o "$out/test"
export VK_DRIVER_FILES="$S2A_LAVAPIPE_ICD" VK_LAYER_PATH="$S2A_VK_LAYER_DIR" VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
. "$repo/android/tests/vk/profile_env.sh"
export VK_LAYER_VALIDATE_SYNC=1
failed=0
# 每个测试进程的外层时限只防挂死。红不红由 t_buf_pre.c 里有上限的等待判（wait_for 单次 10 秒，全文件 11 处顺序等待）。
# 原先 30 秒比「11 处 × 10 秒」还短：门禁机忙时，靠等不到来判红的负对照，还没打出断言就被整个进程掐掉
# （12-19 main ed99d2038 unproved 连红）。被掐时打一行具名原因，不再静默。
run_t() { timeout 300 "$@"; local rc=$?; [ $rc = 124 ] && echo "buf_pre: 进程 300 秒没跑完，被防挂死时限掐掉"; return $rc; }
for dq in ${S2A_BUF_PRE_DQ:-0 1}; do
    log="$out/dq$dq.log"
    if run_t "$out/test" "$dq" >"$log" 2>&1; then
        shm=$out; [ -w /dev/shm ] && shm=/dev/shm   # 清单目录放 tmpfs：落盘的 fsync 不随门禁机磁盘忙闲（t_buf_pre.c temp_dir 同理）
        cache=$(mktemp -d "$shm/s2a-buf-pre-cache.XXXXXXXX")
        if run_t "$out/test" "$dq" persist "$cache" >>"$log" 2>&1; then
            run_t "$out/test" "$dq" resume "$cache" >>"$log" 2>&1 || failed=1
        else
            failed=1
        fi
        if [ -f "$cache/buf_pre.tsv" ]; then rm "$cache/buf_pre.tsv"; fi
        rmdir "$cache"
    else
        failed=1
    fi
    cat "$log"
    if grep -qE 'Validation Error|VUID-|SYNC-HAZARD-' "$log"; then failed=1; fi
done
exit "$failed"
