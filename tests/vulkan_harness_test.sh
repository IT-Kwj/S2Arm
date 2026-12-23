#!/bin/bash
# 门禁覆盖：graphics/vulkan/harness_deps.py graphics/vulkan/runtime/control-tests/ graphics/vulkan/runtime/descriptor-lifetime-tests/ graphics/vulkan/runtime/query-pairing-tests/ graphics/vulkan/runtime/rebind-tests/ graphics/vulkan/runtime/transfer-clear-tests/ graphics/vulkan/runtime/varying-tests/ graphics/vulkan/runtime/zero-mask-attachment-tests/ graphics/vulkan/runtime/AndroidVulkanRuntime.cs graphics/vulkan/wsi/AndroidWindow.cs graphics/vulkan/wsi/NativeLease.cs graphics/vulkan/wsi/RetirementLedger.cs graphics/vulkan/wsi/ForegroundBudget.cs graphics/vulkan/wsi/tests/present_coordinates.py graphics/vulkan/wsi/tests/viewport_lifecycle.py tests/vulkan_harness_test.sh
# 门禁输入：compat/tree/src/Ryujinx.Graphics.Vulkan/ compat/tree/src/Ryujinx.Graphics.Gpu/ compat/tree/src/Ryujinx.Graphics.GAL/ compat/tree/src/Ryujinx.Graphics.Shader/ compat/tree/src/Ryujinx.Common/ compat/tree/src/Spv.Generator/ compat/tree/Directory.Packages.props compat/tree/global.json
# Vulkan 受控宿主回归 9 支（12-09 从「门禁手动」接进门禁：原先都要手传预构建 DLL 目录，门禁机没有固定的依赖目录）：
#   graphics/vulkan/runtime/ 下 control / descriptor-lifetime / query-pairing / rebind / transfer-clear / varying / zero-mask-attachment 七支 run.py，
#   graphics/vulkan/wsi/tests/ 下 present_coordinates.py / viewport_lifecycle.py 两支。都是把真实源码编进受控夹具在宿主 JIT 里跑，不建 GPU 设备、不要显卡。
# 依赖：graphics/vulkan/harness_deps.py 把 Ryujinx.Graphics.Vulkan + Ryujinx.Graphics.Gpu + S2A.Services 三个工程离线合编一次（包源清空、只用本机 NuGet 缓存），
#   DLL 平铺到 build/vulkan_harness_deps/deps，9 支共用；缺 dotnet / 离线缓存缺包 → 「环境未就绪：缺 X」退 75（不记红）。
# 判据：每支按自己的退出码（0 = 各支全部用例 PASS，见各支 results.json / result.json），一支非 0 整步红；末行「N 支，失败 M」。
#   control 只跑一次（验收是十连约 15 分钟，见 android/tests/gate_not_default.tsv）；各支的变异模式（--mutation / --negative-control 等）不在这里跑。
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d "${TMPDIR:-/tmp}/s2a-vkh-XXXXXX"); trap 'rm -rf "$T"' EXIT
mono() { local u; if read -r u _ < /proc/uptime 2> /dev/null; then echo "${u%%.*}"; else echo "$SECONDS"; fi; }   # 单调钟整秒（同 tools/gate.sh，12-22：WSL 墙钟约每 33 秒被校快 2 秒，date / SECONDS 量的时长凭空多出来）；没有 /proc/uptime（Mac）退回 SECONDS
PY=${S2A_PY:-python3}
D=$("$PY" "$H/graphics/vulkan/harness_deps.py" vulkan_harness_deps); r=$?
[ $r = 75 ] && { echo "$D"; exit 75; }
[ $r = 0 ] && [ -d "$D" ] || { echo "不通 依赖现编（rc=${r}）：$(tail -2 <<< "$D" | tr '\n' ' ' | cut -c1-400)"; echo "vulkan_harness：依赖没编出来，9 支都没跑 → 红"; exit 1; }
DN=$("$PY" -c "import sys; sys.path.insert(0, '$H/graphics/vulkan'); import harness_deps; print(harness_deps.dotnet())") || exit 75
n=0; bad=0
one() {   # <名> <命令…>：输出目录各自新建在临时目录下（各支要求输出事先不存在、不在源码 / 依赖树里）
    local nm=$1 s r; shift; n=$((n + 1)); s=$(mono)
    "$@" > "$T/$nm.log" 2>&1 < /dev/null; r=$?
    if [ $r = 0 ]; then echo "通 ${nm}（$(( $(mono) - s )) 秒）：$(tail -1 "$T/$nm.log" | cut -c1-160)"
    else echo "不通 ${nm}（rc=${r}，$(( $(mono) - s )) 秒）：$(tail -4 "$T/$nm.log" | tr '\n' ' ' | cut -c1-500)"; bad=$((bad + 1)); fi
}
one control              timeout 900 "$PY" "$H/graphics/vulkan/runtime/control-tests/run.py"              --dotnet "$DN" --dependencies "$D" --output "$T/control"
one descriptor-lifetime  timeout 900 "$PY" "$H/graphics/vulkan/runtime/descriptor-lifetime-tests/run.py"  --dotnet "$DN" --deps "$D" --out "$T/descriptor-lifetime"
one query-pairing        timeout 900 "$PY" "$H/graphics/vulkan/runtime/query-pairing-tests/run.py"        --dotnet "$DN" --deps "$D" --out "$T/query-pairing"
one rebind               timeout 900 "$PY" "$H/graphics/vulkan/runtime/rebind-tests/run.py"               --dotnet "$DN" --dependencies "$D" --output "$T/rebind"
one transfer-clear       timeout 900 "$PY" "$H/graphics/vulkan/runtime/transfer-clear-tests/run.py"       --dotnet "$DN" --deps "$D" --out "$T/transfer-clear"
one varying              timeout 900 "$PY" "$H/graphics/vulkan/runtime/varying-tests/run.py"              --dotnet "$DN" --deps "$D" --out "$T/varying"
one zero-mask-attachment timeout 900 "$PY" "$H/graphics/vulkan/runtime/zero-mask-attachment-tests/run.py" --dotnet "$DN" --deps "$D" --out "$T/zero-mask-attachment"
one present_coordinates  timeout 900 "$PY" "$H/graphics/vulkan/wsi/tests/present_coordinates.py" --dotnet "$DN" --common-assembly "$D/Ryujinx.Common.dll" --output "$T/present_coordinates"
one viewport_lifecycle   timeout 900 "$PY" "$H/graphics/vulkan/wsi/tests/viewport_lifecycle.py"  --dotnet "$DN" --assemblies "$D" --output "$T/viewport_lifecycle"
echo "vulkan_harness：$n 支，失败 $bad"
[ $bad = 0 ]
