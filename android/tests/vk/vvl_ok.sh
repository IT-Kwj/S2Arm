# SPDX-License-Identifier: Apache-2.0
# 验证层版本门槛（12-19：有宿主只装了系统包的 1.3.275，旧层对 GPL 绘制误报 VUID-vkCmdDraw-None-04007 / 02721、
#   写后写措辞也和新层不同，夹具 grep 对不上，报成像真红的假红）。门槛只在一处定义：tests/vulkan/Dockerfile 的 ARG VVL_SDK（镜像钉的版本）。
# 用法：. android/tests/vk/vvl_ok.sh; s2a_vvl_ok <层目录> → 0 = 不低于门槛；1 = 低于 / 读不出，原因在 S2A_VVL_WHY
s2a_vvl_ok() {
    local dir=$1 df min have a b i
    df="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)/tests/vulkan/Dockerfile"
    min=$(sed -n 's/^ARG VVL_SDK=\([0-9]*\.[0-9]*\.[0-9]*\).*/\1/p' "$df" 2> /dev/null | head -1)
    have=$(sed -n 's/.*"api_version": *"\([0-9.]*\)".*/\1/p' "$dir/VkLayer_khronos_validation.json" 2> /dev/null | head -1)
    [ -n "$min" ] || { S2A_VVL_WHY="读不出版本门槛（${df} 里没有 ARG VVL_SDK）"; return 1; }
    [ -n "$have" ] || { S2A_VVL_WHY="${dir} 的验证层读不出 api_version"; return 1; }
    IFS=. read -r -a a <<< "$have"; IFS=. read -r -a b <<< "$min"
    for i in 0 1 2; do
        [ "${a[i]:-0}" -gt "${b[i]:-0}" ] && return 0
        [ "${a[i]:-0}" -lt "${b[i]:-0}" ] && { S2A_VVL_WHY="${dir} 的验证层是 ${have}，低于镜像钉的 ${min}"; return 1; }
    done
    return 0
}
