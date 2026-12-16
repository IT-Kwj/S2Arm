#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/run.sh 自动发现，单跑 --gather-bias。
set -euo pipefail
repo=$(cd "$(dirname "$0")/../../../.." && pwd)
cd "$repo"
[ "$#" = 0 ] || exit 64
: "${S2A_LAVAPIPE_ICD:?lavapipe required}" "${S2A_VK_LAYER_DIR:?validation required}"
out="$repo/build/vk-gather-bias"
mkdir -p "$out/fixtures"
cc -std=c11 -O1 -Wall -Wextra -Werror -Iandroid/native/direct android/tests/t_spv_gather_bias.c -o "$out/unit"
"$out/unit" "$out/fixtures"
for f in "$out"/fixtures/*.spv; do spirv-val --target-env vulkan1.1 "$f"; done

"${GLSLC:-glslc}" --target-env=vulkan1.1 android/tests/vk/shaders/gather_bias.comp -o "$out/comp.spv"
"$out/unit" "$out/comp.spv" "$out/comp.bias.spv" 1 compute
spirv-val --target-env vulkan1.1 "$out/comp.spv"
spirv-val --target-env vulkan1.1 "$out/comp.bias.spv"
# 不能只检查 spirv-val，新增查询用的图像本身也必须标 NonUniform。
cat > "$out/nonuniform.comp" <<'GLSL'
#version 450
#extension GL_EXT_nonuniform_qualifier : require
layout(local_size_x=8) in;
layout(binding=0) uniform sampler2D tex[8];
layout(std430,binding=1) buffer Out { vec4 taps[]; };
void main() {
    uint i = gl_LocalInvocationIndex;
    taps[i] = textureGather(tex[nonuniformEXT(i)], vec2(0.5));
}
GLSL
"${GLSLC:-glslc}" --target-env=vulkan1.1 "$out/nonuniform.comp" -o "$out/nu.spv"
"$out/unit" "$out/nu.spv" "$out/nu.bias.spv" 1 nonuniform
spirv-val --target-env vulkan1.1 "$out/nu.bias.spv"
spirv-dis --raw-id "$out/nu.bias.spv" > "$out/nu.txt"
img=$(awk '$3=="OpImage" {print $1}' "$out/nu.txt")
grep -Eq "OpDecorate $img NonUniform" "$out/nu.txt"

cc -std=c11 -O1 -Wall -Wextra -Werror android/tests/vk/t_gather_bias.c -lvulkan -o "$out/vk"

export VK_ICD_FILENAMES="$S2A_LAVAPIPE_ICD" VK_DRIVER_FILES="$S2A_LAVAPIPE_ICD"
export VK_LAYER_PATH="$S2A_VK_LAYER_DIR" VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
. "$repo/android/tests/vk/profile_env.sh"
echo 'khronos_validation.validate_sync = true' > "$out/vk_layer_settings.txt"
export VK_LAYER_SETTINGS_PATH="$out/vk_layer_settings.txt"
run_case() {
    local log=$1 rc=0
    timeout 60 "$out/vk" "$out/comp.spv" "$2" > "$log" 2>&1 || rc=$?
    cat "$log"
    if grep -Eq 'Validation (Error|Warning)|VUID-|SYNC-HAZARD-|^FAIL ' "$log"; then exit 1; fi
    [ "$rc" = "$3" ] && grep -q "^gather-bias: $3 failures$" "$log"
}
run_case "$out/run.log" "$out/comp.bias.spv" 0
echo '【负对照开始】'
# 两档喂同一原模块，只有要求纠正边界的第二档必须失败。
run_case "$out/control.log" "$out/comp.spv" 1
echo '【负对照结束】'
# 按后端实际调用顺序对拍 Mali 的显式 LOD 降级。倒序会对合成 Gather 加偏移，却没改双线性权重。
order=$(python3 - <<'PYORDER'
from pathlib import Path
s = Path("android/native/nvn/backend_vulkan.c").read_text()
a = s.index("s2a_spirv_gather_bias(ci.pCode")
b = s.index("nvn_vk_dref_arr(ci.pCode")
print("--bias-first" if a < b else "--bias-last")
PYORDER
)
"${GLSLC:-glslc}" --target-env=vulkan1.1 android/tests/vk/shaders/dref_arr.comp -o "$out/dref.spv"
cc -std=c11 -O1 -Wall -Wextra -Werror -Iandroid/native/nvn android/tests/vk/t_dref_arr.c -lvulkan -lm -o "$out/dref"
rc=0
timeout 120 "$out/dref" "$out/dref.spv" "$order" > "$out/dref.log" 2>&1 || rc=$?
cat "$out/dref.log"
if grep -Eq 'Validation (Error|Warning)|VUID-|SYNC-HAZARD-' "$out/dref.log"; then exit 1; fi
[ "$order" = --bias-first ] && [ "$rc" = 0 ] && grep -q '^RESULT: PASS' "$out/dref.log" || exit 1
echo '【负对照开始】倒序对合成的 Gather 加偏移，LINEAR 必须超差'
rc=0
timeout 120 "$out/dref" "$out/dref.spv" --bias-last > "$out/reversed.log" 2>&1 || rc=$?
if grep -Eq 'Validation (Error|Warning)|VUID-|SYNC-HAZARD-' "$out/reversed.log"; then exit 1; fi
[ "$rc" = 1 ] && grep -q '^FAIL linear' "$out/reversed.log" && grep -q '^RESULT: FAIL' "$out/reversed.log" || exit 1
grep '^dref-arr:' "$out/reversed.log"
echo '【负对照结束】'
echo '【绿】gather-bias：SPIR-V 校验通过，四个纹素均对齐，显式 LOD 组合回归通过，VVL + SyncVal 零报错'
