#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/run.sh 默认档按 standalone/*.sh 通配逐个跑。
# 模拟档不适用 no_vertex_stores：本夹具含顶点阶段写存储图像（case 15/16 WAR 重开与负对照），设备没有 vertexPipelineStoresAndAtomics 时引擎按设计不建此类管线
set -euo pipefail
repo=$(cd "$(dirname "$0")/../../../.." && pwd)
cd "$repo"
: "${S2A_LAVAPIPE_ICD:?lavapipe required}" "${S2A_VK_LAYER_DIR:?validation required}"
suite=${1:-reopen}
out="$repo/build/vk-pd-$suite"
mkdir -p "$out/shaders"
vk=android/tests/vk
glslc=${GLSLC:-glslc}
shader() { "$glslc" --target-env=vulkan1.1 "$2" -o "$out/shaders/$1.spv" "${@:3}"; }
shader fullscreen.vert android/native/nvn/blit_shaders/fullscreen.vert
for f in pass_store_write.frag pass_store_read.vert solid_green.frag; do
    shader "$f" "$vk/shaders/$f"
done
shader publish-tex.vert "$vk/shaders/publish.vert" -DTEX
shader publish-store.vert "$vk/shaders/publish.vert" -DSTORE_IMAGE
shader publish-capture.vert "$vk/shaders/publish.vert" -DCAPTURE
flags=(-D_POSIX_C_SOURCE=200809L -std=c11 -O0 -Wall -Wextra -Werror -Wno-unused-parameter
       -ffunction-sections -fdata-sections -DS2A_ANDROID_VK_BACKEND_NVN_VK=1)
for dir in android/tests/vkhost build/c883-ndk graphics/nvn graphics/nvn/replay graphics/nvn/gfx/nvn graphics/nvn/gfx/nvn/include android/native android/native/nvn android/native/direct runtime/include; do
    flags+=(-I "$repo/$dir")
done
objects=()
for f in "$vk/t_pd_seg_inherit.c" graphics/nvn/replay/nvn_unimpl.c android/native/nvn/{nvn_pipe_flight,nvn_vk_pipe_once,nvn_vk_format,nvn_vk_bcdec,nvn_vk_driver_cache}.c \
         android/native/direct/{vk_device,gs_path}.c android/native/capprobe/capprobe_host.c graphics/nvn/gfx/nvn/nvn_fmt_expand.c runtime/src/s2a_sha256.c; do
    obj="$out/$(basename "$f").o"
    cc "${flags[@]}" -c "$f" -o "$obj"
    objects+=("$obj")
done
build() {
    cc -I "$1" "${flags[@]}" -DPUBLISH_OBSERVER "$vk/t_pd_seg_inherit.c" "${objects[@]}" \
       -Wl,--gc-sections -Wl,--wrap=vkGetDeviceProcAddr -lvulkan -lpthread -lm -o "$1/test"
}
export VK_DRIVER_FILES="$S2A_LAVAPIPE_ICD" VK_LAYER_PATH="$S2A_VK_LAYER_DIR" VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
. "$repo/android/tests/vk/profile_env.sh"
unset VK_LAYER_ENABLES
cat > "$out/vk_layer_settings.txt" <<'SETTINGS'
khronos_validation.validate_sync = true
khronos_validation.syncval_shader_accesses_heuristic = true
SETTINGS
export VK_LAYER_SETTINGS_PATH="$out/vk_layer_settings.txt"
build "$out"
# 跨段负控要保留两个真实提交。GSTORE 有两层冗余保护，两臂共同隔离 pending 的
# 同位检查及开遍时的补交，仅在负臂撤销 gstore_cs_dirty 继承。
python3 - "$out" <<'PY'
import pathlib, sys
src = pathlib.Path("android/native/nvn/backend_vulkan.c").read_text()
def change(text, old, new):
    assert text.count(old) == 1, old
    return text.replace(old, new)
def save(name, text):
    d = pathlib.Path(sys.argv[1]) / name
    d.mkdir(exist_ok=True)
    (d / "backend_vulkan.c").write_text(text)
save("skip-store",change(src,"pay || p->pd_store ||", "pay ||"))
save("no-dirty",change(src, "if (!t || atomic_load_explicit(&t->pd_wr_gen, memory_order_acquire) == c->pd_gen)", "if (!t)"))
save("no-repair",change(src,"const int repair = c->pd_inherited &&", "const int repair = 0 &&"))
save("no-gen",change(src,"c->pd_gen = g_pd_tail.gen;", "c->pd_gen = g_pd_tail.gen + 1;"))
s = change(src, "(pd_get(c->cb) & NVK_PD_W_GSTORE) || ", "")
anchor = "static void pd_vertex_barrier(struct nvn_gpu_cmd_s *c, uint32_t pend) {"
s = change(s, anchor, anchor + "\n    if (pend & NVK_PD_W_GSTORE) return;")
save("paired",s)
save("no-gstore",change(s,"c->gstore_cs_dirty = g_pd_tail.gstore;", "c->gstore_cs_dirty = 0;"))
PY
failed=0
positive() {
    local dir=$1 mode=$2 k=$3 log="$out/positive-$dq-$2-$3.log"
    if ! timeout 60 "$dir/test" "$out/shaders" "$mode" "$k" >"$log" 2>&1 ||
       grep -qE 'Validation (Error|Warning)|VUID-|SYNC-HAZARD-' "$log" ||
       ! grep -q "^pd .* case=$k .* bad=0/64 failures=0$" "$log"; then
        cat "$log"; failed=1; return 1
    fi
    echo "DQ=$dq $(grep '^pd ' "$log") VUID=0 SYNC-HAZARD=0"
}
# 位 0/1/2 开拆分发布 / 段间继承 / 按图重开，位 3 关闭诊断（同时走 DQ 异步交接）。
for dq in 0 1; do
    if [ "$dq" = 1 ]; then export S2A_TEST_NVK_DQ=1; else unset S2A_TEST_NVK_DQ; fi
    if [ "$suite" = reopen ]; then
        modes=(0 4 7 15); cases=({1..8} 15 16 17)
    else
        modes=(0 1 2 3 7 15); cases=({9..14})
    fi
    for mode in "${modes[@]}"; do
        for k in "${cases[@]}"; do positive "$out" "$mode" "$k" || failed=1; done
    done
done
unset S2A_TEST_NVK_DQ
negative() {
    local name=$1 k=$2 site=$3 ref=$out log="$out/$1/run-$2.log" status=0
    local hazard=${4:-READ-AFTER-WRITE}
    if [ "$k" = 10 ]; then ref="$out/paired"; fi
    build "$out/$name"
    # 两臂都用单体管线，便于 SyncVal 归因到 VS 描述符。
    if ! env debug.s2a.nvk_pipe_gpl=0 timeout 60 "$ref/test" "$out/shaders" 7 "$k" >"$out/$name/control.log" 2>&1 ||
       grep -qE 'Validation (Error|Warning)|VUID-|SYNC-HAZARD-' "$out/$name/control.log" ||
       ! grep -q "^pd .* case=$k .* bad=0/64 failures=0$" "$out/$name/control.log"; then
        cat "$out/$name/control.log"; failed=1; return
    fi
    env debug.s2a.nvk_pipe_gpl=0 timeout 60 "$out/$name/test" "$out/shaders" 7 "$k" >"$log" 2>&1 || status=$?
    echo "【负对照开始】$name rc=$status"
    grep -E 'SYNC-HAZARD|^vkQueueSubmit|^vkCmdDraw|^pd |^FAIL|Validation Error|VUID-' "$log" || true
    echo "【负对照结束】"
    if [ "$status" -gt 1 ] || grep -qE 'VUID-|^FAIL .*submit |^FAIL .*completion ' "$log" ||
       ! grep -q "^pd .* case=$k " "$log" || ! grep -Eq "$site" "$log" ||
       ! grep -q "SYNC-HAZARD-$hazard" "$log"; then
        echo "【红】$name 未命中指定 $hazard"; failed=1
    else
        echo "PASS paired $name case=$k $hazard"
    fi
}
if [ "$suite" = reopen ]; then
    negative skip-store 15 'VK_SHADER_STAGE_VERTEX_BIT writes to VkImageView .*read by vkCmdCopyImage' WRITE-AFTER-READ
    negative skip-store 16 'VK_SHADER_STAGE_VERTEX_BIT writes to VkImageView .*read by another vkCmdDraw' WRITE-AFTER-READ
    negative no-dirty 3 'VK_SHADER_STAGE_VERTEX_BIT reads VkImageView .*written by vkCmdEndRenderPass'
else
    build "$out/paired"
    negative no-gen 14 'vkQueueSubmit.*vkCmdDraw .*reads VkImage .*written by vkCmdEndRenderPass'
    negative no-repair 13 'vkQueueSubmit.*vkCmdDraw .*reads VkImage .*written by vkCmdEndRenderPass'
    negative no-gstore 10 'vkQueueSubmit.*vkCmdDraw .*reads VkBuffer .*written by another vkCmdDraw'
fi
exit "$failed"
