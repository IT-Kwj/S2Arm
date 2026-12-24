#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/run.sh 默认档按 standalone/*.sh 通配逐个跑，单跑用 --gpl-warm。
# GPL 并行预热（并行成对数据源 GPL PRE + FS 预热）Lavapipe + VVL + SyncVal + TSan 端到端验证：
#   1) --key-consistency-50（llvmpipe 显式开启阶段集、动态渲染和 EDS）：50 组成对 VS/FS（stages=3，含 shader_retain/content/release）
#      预热后，全部 50 条真实多样化管线（变 VI/PRE/DS/MSAA/格式/混合）100% 命中（warm_hit=50/50, demand miss=0/0），
#      真实渲染像素精准，0 VVL / 0 SyncVal；
#   2) --concurrency：3 路预热 + 1 路按需并发打同一批 32 组键，每键只编 1 次（pre_built=32, fs_built=32），
#      0 VVL / 0 SyncVal，且额外通过 ThreadSanitizer (-fsanitize=thread) 零数据竞争校验；
#   3) --midflight-close：3 路预热在途触发 nvn_gpu_close，全员 <1s 安全退出，0 崩 / 0 UAF / 0 VVL / TSan 洁净；
#   4) 真实 llvmpipe 未设属性，及分别关 GPL、阶段集、动态渲染或 EDS，均不能创建预热库；
#   5) 两条必红负对照：--neg-key-drift-fs（a2c 漂移）与 --neg-key-drift-pre（clip_neg1 漂移）均准确 miss 并报红。
set -euo pipefail
repo=$(cd "$(dirname "$0")/../../../.." && pwd)
out="$repo/build/vk-gpl-warm"
rm -rf "$out"
mkdir -p "$out/shaders"
: "${S2A_LAVAPIPE_ICD:?lavapipe required}" "${S2A_VK_LAYER_DIR:?validation required}"

glslc_bin=${GLSLC:-glslc}
for i in $(seq -w 0 49); do
    idx=$((10#$i))
    if [ $((idx % 3)) -eq 0 ]; then
        cat > "$out/shaders/vs_${i}.vert" <<GLSL
#version 450
layout(set = 0, binding = 0) uniform U0 { vec4 shift; };
layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec4 in_col;
layout(location = 0) out vec4 v_col;
void main() {
    gl_Position = vec4(in_pos + vec3(shift.xy, 0.0), 1.0);
    v_col = in_col + vec4(float(${idx}) * 0.004, float(${idx}) * 0.004, float(${idx}) * 0.004, 0.0);
}
GLSL
        cat > "$out/shaders/fs_${i}.frag" <<GLSL
#version 450
layout(set = 0, binding = 0) uniform F0 { vec4 tint; };
layout(location = 0) in vec4 v_col;
layout(location = 0) out vec4 o;
void main() {
    o = vec4(v_col.rgb + tint.rgb + vec3(float(${idx}) * 0.00001), 1.0);
}
GLSL
    else
        cat > "$out/shaders/vs_${i}.vert" <<GLSL
#version 450
layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec4 in_col;
layout(location = 0) out vec4 v_col;
void main() {
    gl_Position = vec4(in_pos, 1.0);
    v_col = in_col + vec4(float(${idx}) * 0.004, 0.0, 0.0, 0.0);
}
GLSL
        cat > "$out/shaders/fs_${i}.frag" <<GLSL
#version 450
layout(location = 0) in vec4 v_col;
layout(location = 0) out vec4 o;
void main() {
    o = vec4(v_col.rgb + vec3(float(${idx}) * 0.00001), 1.0);
}
GLSL
    fi
done

find "$out/shaders" -maxdepth 1 \( -name '*.vert' -o -name '*.frag' \) -print0 | \
    xargs -0 -P 4 -I {} "$glslc_bin" --target-env=vulkan1.1 {} -o {}.spv

inc=()
if [ -f "$repo/build/c883-ndk/vulkan/vulkan_core.h" ]; then
    inc+=(-I "$repo/build/c883-ndk")
fi
for d in android/tests/vkhost graphics/nvn/third_party/vulkan-headers/include graphics/nvn graphics/nvn/replay \
         graphics/nvn/gfx/nvn graphics/nvn/gfx/nvn/include android/native android/native/nvn android/native/direct runtime/include; do
    inc+=(-I "$repo/$d")
done
src=("$repo/android/tests/vk/t_gpl_warm.c")
for f in android/native/nvn/nvn_pipe_flight.c android/native/nvn/nvn_vk_pipe_once.c \
         android/native/direct/vk_device.c android/native/direct/gs_path.c android/native/capprobe/capprobe_host.c \
         android/native/nvn/nvn_vk_format.c graphics/nvn/gfx/nvn/nvn_fmt_expand.c android/native/nvn/nvn_vk_bcdec.c \
         android/native/nvn/nvn_vk_driver_cache.c runtime/src/s2a_sha256.c graphics/nvn/replay/nvn_unimpl.c \
         graphics/nvn/gfx/nvn/nvn_tex.c graphics/nvn/gfx/tex/nvn_deswizzle.c; do
    src+=("$repo/$f")
done

printf '#include "%s"\n' "$repo/android/native/nvn/backend_vulkan.c" > "$out/backend_wrap.c"

cc -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -ffunction-sections -fdata-sections -DS2A_ANDROID_VK_BACKEND_NVN_VK=1 -DS2A_NVK_BACKEND_HOST_TEST=1 \
    "${inc[@]}" "$out/backend_wrap.c" "${src[@]}" -Wl,--gc-sections -lvulkan -lpthread -lm -o "$out/test"

export VK_ICD_FILENAMES="$S2A_LAVAPIPE_ICD" VK_DRIVER_FILES="$S2A_LAVAPIPE_ICD"
export VK_LAYER_PATH="$S2A_VK_LAYER_DIR" VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
. "$repo/android/tests/vk/profile_env.sh"
cat > "$out/vk_layer_settings.txt" <<'SETTINGS'
khronos_validation.validate_sync = true
khronos_validation.syncval_shader_accesses_heuristic = true
SETTINGS
export VK_LAYER_SETTINGS_PATH="$out/vk_layer_settings.txt"

diagnostic='Validation (Error|Warning)|VUID-|SYNC-HAZARD-'
for mode in --key-consistency-50 --concurrency --midflight-close --driver-default --no-gpl --no-sets --no-dynrender --no-eds; do
    log="$out/run${mode}.log"
    timeout 180 "$out/test" "$out/shaders" "$mode" > "$log" 2>&1 || { cat "$log"; exit 1; }
    if grep -qE "$diagnostic" "$log"; then
        echo "【红】gpl-warm $mode VVL/SyncVal error:" >&2
        cat "$log" >&2
        exit 1
    fi
    grep -E '^GPL_WARM_|^gpl-warm |nvk gpl stats' "$log" || true
    grep -q "gpl-warm ${mode}: failures=0" "$log"
    echo "【绿】gpl-warm ${mode}：0 failures，VVL + SyncVal 0 错 0 告警"
done

echo '【负对照开始】gpl-warm'
# 只接受对应键漂移的单条断言失败。超时、崩溃、其他失败和校验层诊断都不能算命中。
check_key_drift() {
    local mode=$1 expected=$2 log="$out/run$1.log" rc=0
    timeout 120 "$out/test" "$out/shaders" "$mode" > "$log" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || [ "$(grep '^FAIL ' "$log" | sed -E 's|^FAIL .*t_gpl_warm[.]c:[0-9]+: ||')" != "$expected" ] ||
       [ "$(grep '^gpl-warm ' "$log")" != "gpl-warm $mode: failures=1" ] || grep -qE "$diagnostic" "$log"; then
        echo '【负对照结束】'
        echo "【红】负对照 $mode 未单独命中目标断言（rc=${rc}）" >&2
        cat "$log" >&2
        exit 1
    fi
    echo "【绿】负对照 $mode $(grep '^NEG_KEY_DRIFT(' "$log") rc=1 failures=1，VVL + SyncVal 0 错 0 告警"
}
check_key_drift --neg-key-drift-fs 'NEG_KEY_DRIFT_FS: a2c mismatch missed warm FS (warm_hit_fs=0)'
check_key_drift --neg-key-drift-pre 'NEG_KEY_DRIFT_PRE: clip_neg1 mismatch missed warm PRE (warm_hit_pre=0)'
echo '【负对照结束】'

# TSan 并发 & 在途关机竞态验证（去除 VVL 层，专测 C 层锁/原子数据竞争）
tsan_runner=()
if cc -fsanitize=thread -x c - -o "$out/tsan_probe" <<< 'int main(void){return 0;}' 2>/dev/null; then
    # 有 setarch 就一律关本进程地址随机化再跑：WSL2 / Ubuntu 24.04 内核 mmap_rnd_bits=32 时 TSan 起进程时好时坏，裸跑探针碰巧过了、正式跑照样 FATAL
    if command -v setarch >/dev/null 2>&1 && setarch "$(uname -m)" -R "$out/tsan_probe" >/dev/null 2>&1; then
        tsan_runner=(setarch "$(uname -m)" -R env)
    elif "$out/tsan_probe" >/dev/null 2>&1; then
        tsan_runner=(env)
    fi
fi
if [ "${#tsan_runner[@]}" -gt 0 ]; then
    cc -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -std=c11 -O1 -g -fsanitize=thread -Wall -Wextra -Werror -Wno-unused-parameter \
        -ffunction-sections -fdata-sections -DS2A_ANDROID_VK_BACKEND_NVN_VK=1 -DS2A_NVK_BACKEND_HOST_TEST=1 \
        "${inc[@]}" "$out/backend_wrap.c" "${src[@]}" -Wl,--gc-sections -lvulkan -lpthread -lm -o "$out/test_tsan"
    cat > "$out/tsan.supp" <<'SUPP'
# 只压 Mesa lavapipe 软件驱动（libvulkan_lvp.so）并发建管线/析构内部竞争，
# 不压本后端与测试代码的 C 级数据竞争及 pthread_mutex_destroy/cond_destroy 竞态。
race:libvulkan_lvp.so
SUPP
    for tmode in --concurrency --midflight-close; do
        tlog="$out/tsan${tmode}.log"
        "${tsan_runner[@]}" -u VK_INSTANCE_LAYERS -u VK_LAYER_PATH -u VK_LAYER_SETTINGS_PATH \
            TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1:print_suppressions=1:suppressions=$out/tsan.supp" \
            timeout 180 "$out/test_tsan" "$out/shaders" "$tmode" > "$tlog" 2>&1 || { cat "$tlog"; exit 1; }
        if grep -q 'WARNING: ThreadSanitizer' "$tlog"; then
            echo "【红】gpl-warm TSan $tmode 检出数据竞争：" >&2
            cat "$tlog" >&2
            exit 1
        fi
        grep -E '^GPL_WARM_|^gpl-warm |^ThreadSanitizer: Matched|^[0-9]+ race:' "$tlog" || true
        grep -q "gpl-warm ${tmode}: failures=0" "$tlog"
        echo "【绿】gpl-warm TSan ${tmode}：0 data race，0 failures"
    done
else
    echo "【跳过】当前内核地址空间映射不支持 TSan 运行时（见宿主/原生 ARM64 TSan 实测）"
fi
