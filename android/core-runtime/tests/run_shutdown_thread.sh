#!/usr/bin/env bash
# Build the production managed composition and exercise its shutdown entry on a fresh thread.
# The parked guest is a controlled host thread; this does not prove native park or device behavior.
set -euo pipefail
root=$(cd "$(dirname "$0")/../../.." && pwd -P)
. "$root/tests/lib/verdict.sh"   # 12-15 门禁洞：退出 0 还要见到测试程序自己的收尾行（0 用例 / Main 前退出判红）
art=${1:?external artifact directory required}
dotnet=${2:-dotnet}
mkdir -p "$art"
art=$(cd "$art" && pwd -P)
"$dotnet" build "$root/services/S2A.Services.Tests/S2A.Services.Tests.csproj" -c Release -p:ArtifactsPath="$art" -nologo -v q
"$dotnet" build "$root/android/cs/aot/S2A.Android.Aot.csproj" -c Release -p:PublishAot=false -p:ArtifactsPath="$art" -nologo -v q
services="$art/bin/S2A.Services.Tests/release"
aot="$art/bin/S2A.Android.Aot/release"
"$dotnet" build "$root/android/core-runtime/tests/AndroidRuntime.Tests.csproj" -c Release -nologo -v q \
  -p:ArtifactsPath="$art" -p:ServicesDirectory="$services" -p:AudioAssembly="$aot/S2A.Audio.AAudio.dll" \
  -p:VulkanAssembly="$aot/Ryujinx.Graphics.Vulkan.dll" -p:GpuAssembly="$aot/Ryujinx.Graphics.Gpu.dll" \
  -p:MemoryAssembly="$aot/Ryujinx.Memory.dll" -p:GpuSourceRoot="$root"
need_verdict '^Android shutdown shutdown-new-thread-parked: [1-9][0-9]* assertions passed;' timeout 20 "$dotnet" "$art/bin/AndroidRuntime.Tests/release/AndroidRuntime.Tests.dll" shutdown-new-thread-parked
# 资源消费者（真 Exports.Initialize 的游戏数据校验 / RomFS 读取，主机夹具）：原先这两个场景写好了却没有调用方（11-16 安卓包带 romfs.std
#   起局被启动校验拦下才发现），接进来让整套真跑
need_verdict '^Actual resource consumers resource-control: [1-9][0-9]* assertions passed;' timeout 20 "$dotnet" "$art/bin/AndroidRuntime.Tests/release/AndroidRuntime.Tests.dll" resource-control
need_verdict '^Actual resource consumers resource-romfs: [1-9][0-9]* assertions passed;' timeout 20 "$dotnet" "$art/bin/AndroidRuntime.Tests/release/AndroidRuntime.Tests.dll" resource-romfs
# 线程挂接（AttachThreadTests：C 新建的 pthread 第一次进托管就是生产导出 AndroidGameRuntime.AttachThread，主机夹具）：场景与 C 夹具
#   AttachThreadFixture.c 原先都写好了却没人编没人跑（12-18 单测接线扫描纳入 C 源后查出），接进来。场景名从 AttachThreadTests.cs 里取
mkdir -p "$art/attach-fixture"
attach_lib="$art/attach-fixture/libs2a_attach_fixture.so"
"${CC:-cc}" -shared -fPIC -O1 -Wall -Werror -I"$root/android/native/runtime" -I"$root/runtime/include" \
  -o "$attach_lib" "$root/android/core-runtime/tests/AttachThreadFixture.c" -lpthread
attach_scenarios=$(grep -o '"attach-[a-z-]*"' "$root/android/core-runtime/tests/AttachThreadTests.cs" | tr -d '"' | sort -u)
[ "$(printf '%s\n' "$attach_scenarios" | grep -c .)" -ge 5 ] || { echo "🔴 attach-* 场景只取到 $(printf '%s\n' "$attach_scenarios" | grep -c .) 个（期望 ≥ 5）：$attach_scenarios"; exit 1; }
for scenario in $attach_scenarios; do
    need_verdict "^Android thread attachment ${scenario}: [1-9][0-9]* assertions passed;" timeout 20 "$dotnet" "$art/bin/AndroidRuntime.Tests/release/AndroidRuntime.Tests.dll" "$scenario" "$attach_lib"
done
# 真 HorizonHost 服务线程起局失败 / 取消 / 截止 / 就绪竞争（HorizonStartupTests，主机夹具）：原先写好了却没有调用方，接进来让整套真跑。
#   场景里注入的服务异常会打「【红】Horizon 服务 … 入口/清理异常」「Android session failed」，是按设计的，夹在负对照标记里不进门禁红步摘要
echo "【负对照开始】horizon-* 场景注入服务异常"
#   场景名从 HorizonStartupTests.cs 里取（新写的场景自动有调用方，不再出现「写好了没人跑」）
scenarios=$(grep -o '"horizon-[a-z-]*"' "$root/android/core-runtime/tests/HorizonStartupTests.cs" | tr -d '"' | sort -u)
[ "$(printf '%s\n' "$scenarios" | grep -c .)" -ge 8 ] || { echo "🔴 horizon-* 场景只取到 $(printf '%s\n' "$scenarios" | grep -c .) 个（期望 ≥ 8）：$scenarios"; exit 1; }
for scenario in $scenarios; do
    need_verdict "^Actual Horizon startup ${scenario}: [1-9][0-9]* assertions passed;" timeout 120 "$dotnet" "$art/bin/AndroidRuntime.Tests/release/AndroidRuntime.Tests.dll" "$scenario"
done
echo "【负对照结束】"
