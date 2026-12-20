#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/run.sh 默认档按 standalone/*.sh 通配逐个跑。
set -euo pipefail
repo=$(cd "$(dirname "$0")/../../../.." && pwd)
cd "$repo"
: "${S2A_LAVAPIPE_ICD:?lavapipe required}" "${S2A_VK_LAYER_DIR:?validation required}"
out="$repo/build/vk-cs-publish"
mkdir -p "$out/shaders"
vk=android/tests/vk
glslc=${GLSLC:-glslc}
shader() { "$glslc" --target-env=vulkan1.1 "$2" -o "$out/shaders/$1.spv" "${@:3}"; }
shader fullscreen.vert android/native/nvn/blit_shaders/fullscreen.vert
for f in pass_store_write.frag pass_store_read.vert pass_store_read.frag solid_green.frag publish.vert publish.comp; do
    shader "$f" "$vk/shaders/$f"
done
shader publish-ubo.vert "$vk/shaders/publish.vert" -DUBO
shader publish-tex.vert "$vk/shaders/publish.vert" -DTEX
shader publish-img.comp "$vk/shaders/publish.comp" -DIMAGE
flags=(-D_POSIX_C_SOURCE=200809L -std=c11 -O0 -Wall -Wextra -Werror -Wno-unused-parameter
       -ffunction-sections -fdata-sections -DS2A_ANDROID_VK_BACKEND_NVN_VK=1)
for dir in android/tests/vkhost build/c883-ndk graphics/nvn graphics/nvn/replay graphics/nvn/gfx/nvn graphics/nvn/gfx/nvn/include android/native android/native/nvn android/native/direct runtime/include; do
    flags+=(-I "$repo/$dir")
done
objects=()
for f in "$vk/t_cs_publish_split.c" graphics/nvn/replay/nvn_unimpl.c android/native/nvn/{nvn_pipe_flight,nvn_vk_pipe_once,nvn_vk_format,nvn_vk_bcdec,nvn_vk_driver_cache}.c \
         android/native/direct/{vk_device,gs_path}.c android/native/capprobe/capprobe_host.c graphics/nvn/gfx/nvn/nvn_fmt_expand.c runtime/src/s2a_sha256.c; do
    obj="$out/$(basename "$f").o"
    cc "${flags[@]}" -c "$f" -o "$obj"
    objects+=("$obj")
done
build() {
    cc -I "$1" "${flags[@]}" -DPUBLISH_OBSERVER "$vk/t_cs_publish_split.c" "${objects[@]}" \
       -Wl,--gc-sections -lvulkan -lpthread -lm -o "$1/test"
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
failed=0
for dq in 0 1; do
    if [ "$dq" = 1 ]; then export S2A_TEST_NVK_DQ=1; else unset S2A_TEST_NVK_DQ; fi
    for flag in 0 1; do
        for k in {1..8}; do
            log="$out/$dq-$flag-$k.log"
            if ! timeout 60 "$out/test" "$out/shaders" "$flag" "$k" >"$log" 2>&1 ||
               grep -qE 'Validation (Error|Warning)|VUID-|SYNC-HAZARD-' "$log" ||
               ! grep -q "^publish split=$flag case=$k .* bad=0/64 failures=0$" "$log"; then
                cat "$log"; failed=1
            else
                echo "DQ=$dq $(grep '^publish ' "$log") VUID=0 SYNC-HAZARD=0"
            fi
        done
    done
done
# 只编译临时副本，逐条核对锚点。负控和正控共享其余对象、着色器、层设置。
python3 - "$out" <<'PY'
import pathlib, sys
src = pathlib.Path("android/native/nvn/backend_vulkan.c").read_text()
# 除了上面的完整生产路径，用配对夹具隔离有双重保护的边。两臂都撤下相同的旁路，
# 先要求未变异臂像素和校验全绿，再只改变一处发布逻辑。隔离结果不能解读成生产路径必报冒险。
def isolate(old, new):
    global src
    assert src.count(old) == 1, old
    src = src.replace(old, new)

# 2：① 的间接取参也会给 VS 排序。3：① 和通道入口依赖都已经覆盖颜色 LOAD。
# 6：GSTORE 还有开通道时的顶点屏障。7/8：待交附件会在派发或绑定时再交出依赖、触发重开。
isolate("static void pd_vertex_barrier(struct nvn_gpu_cmd_s *c, uint32_t pend) {",
        "static int isolate_case;\nstatic void pd_vertex_barrier(struct nvn_gpu_cmd_s *c, uint32_t pend) {")
isolate("    mem_barrier(c, pd_src_stages(pend),",
        "    if (isolate_case != 6 || !(pend & NVK_PD_W_GSTORE)) mem_barrier(c, pd_src_stages(pend),")
isolate("    if (c->pass_need_in_dep) {", "    if (c->pass_need_in_dep && isolate_case != 3) {")
barrier = "void nvn_gpu_barrier(nvn_gpu_cmd ch, uint32_t nvn_bits) {"
isolate(barrier, barrier + """
    if (getenv("PUBLISH_ISOLATE")) isolate_case = atoi(getenv("PUBLISH_ISOLATE"));
    if (isolate_case == 7 || isolate_case == 8) ch->open_att_n = 0;""")
isolate("        scoped_barrier(c, dst);\n        // 源不含附件",
        "        if (isolate_case != 3) scoped_barrier(c, isolate_case == 2 ? BAR_FRAG : dst);\n        // 源不含附件")
start = src.index("void nvn_gpu_barrier(")
end = src.index("\n}", start)
body = src[start:end]
cs = "VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT"
tx = "VK_PIPELINE_STAGE_TRANSFER_BIT"
changes = {

    "no-transfer": (cs + " | " + tx, cs),
    "no-compute": (cs + " | " + tx, tx),
    "no-gstore": ("c->gstore_cs_dirty || (pd_get(c->cb) & NVK_PD_W_GSTORE) || ", ""),
    "no-owed": ("c->cs_owed = 1;", "c->cs_owed = 0;"),
    "no-load": ("VK_PIPELINE_STAGE_ALL_COMMANDS_BIT", "VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT"),
    "clear-attach": ("NVK_PD_W_XFER_IMG | NVK_PD_W_COMPUTE", "NVK_PD_W_XFER_IMG | NVK_PD_W_COMPUTE | NVK_PD_W_ATTACH"),
    "allow-high": ("~(narrow | SH)", "~(narrow | SH | 0x100u)"),
}
control = pathlib.Path(sys.argv[1]) / "paired"
control.mkdir(exist_ok=True)
(control / "backend_vulkan.c").write_text(src)
for name, (old, new) in changes.items():
    assert body.count(old) == 1, name
    path = pathlib.Path(sys.argv[1]) / name
    path.mkdir(exist_ok=True)
    (path / "backend_vulkan.c").write_text(src[:start] + body.replace(old,new) + src[end:])
PY
unset S2A_TEST_NVK_DQ
build "$out/paired"
negative() {
    local name=$1 k=$2 hazard=$3 site=$4 log="$out/$1/run.log" status=0
    local control="$out/$name/control.log"
    local opts=(debug.s2a.nvk_pipe_gpl=0)
    if [ "$k" != 1 ] && [ "$k" != 5 ]; then opts+=("PUBLISH_ISOLATE=$k"); fi
    if ! env "${opts[@]}" timeout 60 "$out/paired/test" "$out/shaders" 1 "$k" >"$control" 2>&1 ||
       grep -qE 'Validation (Error|Warning)|VUID-|SYNC-HAZARD-' "$control" ||
       ! grep -q "^publish split=1 case=$k .* bad=0/64 failures=0$" "$control"; then
        cat "$control"; echo "【红】$name 配对正控失败"; failed=1; return
    fi
    build "$out/$name"
    env "${opts[@]}" timeout 60 "$out/$name/test" "$out/shaders" 1 "$k" >"$log" 2>&1 || status=$?
    echo "【负对照开始】$name rc=$status"
    grep -E 'SYNC-HAZARD|^vkCmd|^publish |route case|lost |Validation Error|VUID-|^commit ' "$log" || true
    echo "【负对照结束】"
    if [ "$status" -gt 1 ] || grep -qE 'VUID-|^commit ' "$log" ||
       ! grep -q "^publish split=1 case=$k " "$log" || ! grep -Eq "$site" "$log" ||
       { [ "$hazard" = route ] && [ "$status" -ne 1 ]; } ||
       { [ "$hazard" != route ] && ! grep -q "SYNC-HAZARD-$hazard" "$log"; }; then
        echo "【红】$name 未命中指定判据"; failed=1
    else
        echo "PASS paired $name case=$k $hazard"
    fi
}
negative no-transfer 2 READ-AFTER-WRITE 'VK_SHADER_STAGE_VERTEX_BIT reads VkBuffer .*written by vkCmdCopyBuffer'
negative no-compute 1 READ-AFTER-WRITE 'vkCmdDrawIndirect.*written by vkCmdDispatch'
negative no-gstore 6 READ-AFTER-WRITE 'VK_SHADER_STAGE_VERTEX_BIT reads VkBuffer .*written by another vkCmdDraw'
negative no-owed 7 WRITE-AFTER-READ 'VK_SHADER_STAGE_COMPUTE_BIT writes to VkBuffer .*read by vkCmdDraw'
negative no-load 3 READ-AFTER-WRITE 'vkCmdBeginRenderPass.*reads the color aspect of attachment'
negative clear-attach 8 READ-AFTER-WRITE 'VK_SHADER_STAGE_VERTEX_BIT reads VkImageView .*written by vkCmdEndRenderPass'
negative allow-high 5 route 'route case=5 barriers=2 owed=1'
exit "$failed"
