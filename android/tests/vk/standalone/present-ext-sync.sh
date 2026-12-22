#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/run.sh 默认档按 standalone/*.sh 通配逐个跑（run.sh 末段 for 循环），单独跑用 run.sh --<名>
# 上屏外部同步的两条兜底（t_present_ext_sync.c 文件头）：完成 fd 拿不出时回 -1 前段已做完；等待 fd 导入不了时提交前主机等到它发出。
# 负对照两支：去掉取完成 fd 时的主机等 / 导入失败改回「关掉 fd 不等」，各自那几例必须红、其余照绿。
set -euo pipefail
repo=$(cd "$(dirname "$0")/../../../.." && pwd)
mode=${1:-}
case "$mode" in ''|--negative-done-nowait|--negative-import-skip) ;; *) exit 64 ;; esac
out="$repo/build/vk-present-ext-sync"
mkdir -p "$out"
: "${S2A_LAVAPIPE_ICD:?lavapipe required}" "${S2A_VK_LAYER_DIR:?validation required}"
[ -f "$repo/build/c883-ndk/vulkan/vulkan_core.h" ] || { echo 'NDK 29 headers missing' >&2; exit 2; }
inc=(-I "$repo/build/c883-ndk")
for d in android/tests/vkhost graphics/nvn graphics/nvn/replay graphics/nvn/gfx/nvn \
         graphics/nvn/gfx/nvn/include android/native android/native/nvn android/native/direct runtime/include; do
    inc+=(-I "$repo/$d")
done
src=("$repo/android/tests/vk/t_present_ext_sync.c")
for f in android/native/nvn/backend_vulkan.c android/native/nvn/nvn_pipe_flight.c android/native/nvn/nvn_vk_pipe_once.c \
         android/native/direct/vk_device.c android/native/direct/gs_path.c android/native/capprobe/capprobe_host.c \
         android/native/nvn/nvn_vk_format.c graphics/nvn/gfx/nvn/nvn_fmt_expand.c android/native/nvn/nvn_vk_bcdec.c \
         android/native/nvn/nvn_vk_driver_cache.c runtime/src/s2a_sha256.c graphics/nvn/replay/nvn_unimpl.c; do
    src+=("$repo/$f")
done
binary="$out/test"; log="$out/run.log"
if [ -n "$mode" ]; then
    python3 - "$repo/android/native/nvn" "$out" "$mode" <<'PY'
import pathlib, sys
root, out, mode = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), sys.argv[3]
source = (root / 'backend_vulkan_wsi.inc').read_text()
if mode == '--negative-done-nowait':
    before, after = 'if (fd < 0 && seq) {', 'if (0 && fd < 0 && seq) {'
else:
    before, after = 'else ni_host_wait(xwfd);', 'else close(xwfd);'
assert source.count(before) == 1, 'mutation anchor changed'
(out / 'wsi_mutant.inc').write_text(source.replace(before, after))
backend = (root / 'backend_vulkan.c').read_text()
anchor = '#include "backend_vulkan_wsi.inc"'
assert backend.count(anchor) == 1
(out / 'backend_mutant.c').write_text(backend.replace(anchor, '#include "wsi_mutant.inc"'))
PY
    src[1]="$out/backend_mutant.c"
    binary="$out/test-${mode#--}"; log="$out/${mode#--}.log"
fi
cc -D_POSIX_C_SOURCE=200809L -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -ffunction-sections -fdata-sections -DS2A_ANDROID_VK_BACKEND_NVN_VK=1 "${inc[@]}" "${src[@]}" \
    -Wl,--wrap=vkQueueSubmit -Wl,--wrap=vkWaitForFences -Wl,--wrap=vkGetDeviceProcAddr \
    -Wl,--gc-sections -lvulkan -lpthread -lm -o "$binary"
export VK_ICD_FILENAMES="$S2A_LAVAPIPE_ICD" VK_DRIVER_FILES="$S2A_LAVAPIPE_ICD"
export VK_LAYER_PATH="$S2A_VK_LAYER_DIR" VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
. "$repo/android/tests/vk/profile_env.sh"
cat > "$out/vk_layer_settings.txt" <<'SETTINGS'
khronos_validation.validate_sync = true
SETTINGS
export VK_LAYER_SETTINGS_PATH="$out/vk_layer_settings.txt"
set +e
timeout 120 "$binary" > "$log" 2>&1
rc=$?
set -e
if grep -qE 'Validation Error|VUID-|SYNC-HAZARD-|fixture failure' "$log"; then cat "$log"; exit 1; fi
summary=$(grep -E '^present-ext-sync semaphore_fd=[01] cases=[0-9]+ failures=[0-9]+$' "$log" || true)
[ -n "$summary" ] || { cat "$log"; exit 1; }
fdcap=$(sed -E 's/.*semaphore_fd=([01]).*/\1/' <<<"$summary")
want_cases=$((3 + 3 * fdcap))   # 无扩展两例 + 导入失败一例；设备真能导出 SYNC_FD 时多「导出成功对照」「导出成功但回 -1」「导出失败」三例
grep -q " cases=$want_cases " <<<"$summary" || { cat "$log"; exit 1; }
if [ -z "$mode" ]; then
    cat "$log"
    [ "$rc" = 0 ] && grep -q ' failures=0$' <<<"$summary" || exit 1
    echo "【绿】present ext sync: $want_cases cases (semaphore_fd=$fdcap), validation 0 errors"
    echo '【负对照开始】'
    for m in done-nowait import-skip; do bash "$0" "--negative-$m"; done
    echo '【负对照结束】'
    exit 0
fi
if [ "$mode" = --negative-done-nowait ]; then reds=(done-no-extension); [ "$fdcap" = 1 ] && reds+=(done-export-minus1 done-export-fails)
    # 对照例：驱动自己回 -1（规范允许的「已发出」，部分 Mesa 版本如此）时走的也是这条主机等，去掉它同样红
    grep -q "^present-ext-sync case=done-exported .*export_fd=-1 " "$log" && reds+=(done-exported)
else reds=(wait-import-fails); fi
[ "$rc" = 1 ] && grep -q " failures=${#reds[@]}$" <<<"$summary" || { cat "$log"; exit 1; }
for name in "${reds[@]}"; do grep -q "^present-ext-sync case=$name ok=0 " "$log" || { cat "$log"; exit 1; }; done
echo "present-ext-sync $mode: PASS (${#reds[@]} expected reds: ${reds[*]}; other cases green; validation clean)"
