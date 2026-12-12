#!/bin/bash
# 门禁覆盖：graphics/tools/shbake/FoutStatic.cs graphics/tools/shbake/Program.cs graphics/tools/shbake/tests/t_fout_rule.py graphics/tools/shbake/tests/fout_static/ graphics/dsx/ tests/shbake_fout_rule_test.sh
# 门禁输入：graphics/tools/shbake/ graphics/dsx/ graphics/third_party/spirv_cross/ compat/tree/src/Ryujinx.Graphics.Vulkan/Shaders/SpirvBinaries/ compat/tree/src/Ryujinx.Graphics.Vulkan/Effects/Shaders/
# 片元「按整数位写」两套判定的对拍 graphics/tools/shbake/tests/t_fout_rule.py（12-09 从「门禁手动」接进门禁：原先要手给 S2A.ShBake、libdsx 和 SPIR-V 目录）：
#   甲 = S2A.ShBake fout-int-mask-list（SPIR-V 层 FoutStatic），乙 = libdsx nxgal_dmsh_xc 翻成 MSL 后按直连 Dsh.FsUint 的写法认；判据 乙 ⊆ 甲（乙多判 / MSL 翻译失败 = 红，乙漏判只列出）。
# 本入口自备三样：S2A.ShBake 现编（同 t_fout_static.sh，经 tools/cs_cache.sh）；libdsx 按宿主现编（Linux build/dsx/linux/libdsx.so、macOS build/dsx/libdsx.dylib）；
#   考卷 = 仓库内的 SPIR-V：fout_static 三支手写片元（spirv-as 现汇编，int_fs 带整数 bitcast 写颜色）+ compat 里随 Vulkan 后端的 *.spv。不用游戏着色器（不进仓）。
# 射程：末行报片元支数与考卷构成；片元少于 3 支（三支手写都该是片元）或 compat 的 .spv 一支都没有 = 考卷没备齐 → 红，不许缩水报绿。缺 dotnet / spirv-as / C 编译器 → 「环境未就绪：缺 X」退 75。
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d "${TMPDIR:-/tmp}/s2a-fout-rule-XXXXXX"); trap 'rm -rf "$T"' EXIT
PY=${S2A_PY:-python3}; DN=${DOTNET:-$HOME/.dotnet/dotnet}; [ -x "$DN" ] || DN=$(command -v dotnet) || { echo "环境未就绪：缺 dotnet SDK"; exit 75; }
export DOTNET_ROOT=${DOTNET_ROOT:-$(cd "$(dirname "$("$PY" -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$DN")")" && pwd)}   # S2A.ShBake 是 apphost，按它找运行时（~/.dotnet 不是缺省安装位置）
command -v spirv-as > /dev/null || { echo "环境未就绪：缺 spirv-as（SPIRV-Tools）"; exit 75; }
O=$H/build/shbake_fout_rule; mkdir -p "$O"
bash "$H/tools/cs_cache.sh" "$O/art" "$O/bin" "$H/graphics/tools/shbake/S2A.ShBake.csproj" -- "$DN" build -c Release "$H/graphics/tools/shbake/S2A.ShBake.csproj" \
  --artifacts-path "$O/art" -p:OutDir="$O/bin/" > "$O/build_shbake.log" 2>&1 < /dev/null \
  || { echo "不通 编 S2A.ShBake：$(grep -E ' error ' "$O/build_shbake.log" | sort -u | head -3 | tr '\n' ' ' | cut -c1-400)"; exit 1; }
if [ "$(uname)" = Darwin ]; then LIB=$H/build/dsx/libdsx.dylib; else LIB=$H/build/dsx/linux/libdsx.so; fi
command -v "${CXX:-c++}" > /dev/null || { echo "环境未就绪：缺 C++ 编译器（编 libdsx）"; exit 75; }
make -s -C "$H/graphics/dsx" "$LIB" > "$O/build_dsx.log" 2>&1 < /dev/null || { echo "不通 编 ${LIB#$H/}：$(tail -3 "$O/build_dsx.log" | tr '\n' ' ' | cut -c1-400)"; exit 1; }
C=$T/corpus; mkdir -p "$C"
for f in "$H"/graphics/tools/shbake/tests/fout_static/*.spvasm; do
  spirv-as --target-env vulkan1.0 "$f" -o "$C/$(basename "$f" .spvasm).spv" || { echo "不通 汇编 ${f#$H/}"; exit 1; }
done
# compat 的 .spv 按目录列（不靠 git ls-files：树不是 git 仓库时会一支都进不来、射程从 19 掉到 3 还报绿）；一支都没有 = 考卷没备齐，红
nc=0; for f in "$H"/compat/tree/src/Ryujinx.Graphics.Vulkan/Shaders/SpirvBinaries/*.spv "$H"/compat/tree/src/Ryujinx.Graphics.Vulkan/Effects/Shaders/*.spv; do
  [ -f "$f" ] || continue; r=${f#$H/}; cp "$f" "$C/$(echo "$r" | tr / _)"; nc=$((nc + 1)); done
[ $nc -ge 1 ] || { echo "shbake_fout_rule：compat 里的 .spv 一支都没找到 → 考卷没备齐，红"; exit 1; }
o=$("$PY" "$H/graphics/tools/shbake/tests/t_fout_rule.py" "$O/bin/S2A.ShBake" "$LIB" "$C" 2>&1); r=$?
echo "$o"
nf=$(sed -n 's/^片元 \([0-9]*\) 支.*/\1/p' <<< "$o" | head -1)
[ "${nf:-0}" -ge 3 ] || { echo "shbake_fout_rule：片元只有 ${nf:-0} 支（手写三支都该是片元）→ 考卷没备齐，红"; exit 1; }
echo "shbake_fout_rule：片元 $nf 支（考卷 手写 3 支 + compat ${nc} 支），t_fout_rule 退出码 $r"
exit $r
