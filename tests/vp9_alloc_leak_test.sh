#!/usr/bin/env bash
# 门禁覆盖：compat/tree/src/Ryujinx.Graphics.Nvdec.Vp9/* tests/vp9_alloc_leak/*
# VP9 托管解码器每帧缓冲不泄漏（11-07 GRID Autosport 开场视频：解码失败的帧不还池，之后每帧池外分配永不释放，宿主实占每帧约 +2 MB 到 8 GB 被杀）；只跑解码器本身
set -euo pipefail
H=$(cd "$(dirname "$0")/.." && pwd -P)
. "$H/tests/lib/verdict.sh"   # 12-15 门禁洞：退出 0 还要见到测试程序自己的收尾行（0 用例 / Main 前退出判红）
P="$H/tests/vp9_alloc_leak/Vp9AllocLeak.csproj"
export MSBUILDDISABLENODEREUSE=1
command -v dotnet >/dev/null || { echo 'missing .NET SDK' >&2; exit 75; }
cd "$H/compat/tree"   # SDK（global.json）与包源（nuget.config）跟当前目录走
dotnet build "$P" -c Release -m:1 -p:UseSharedCompilation=false --nologo -v q
# ③ 要走多线程分块路径：解码器按 min(4, 核数 / 2) > 1 选它，即 .NET 看到的核数 ≥ 4。门禁按步给 CPU 额度时设 DOTNET_PROCESSOR_COUNT（如 2），
#   多线程路径就不走、③ 判红（12-18 Mac 门禁台）。测试程序看到的核数钉在最低够用的 4（解码起 2 个工作线程），不随额度；
#   本机真实核数不到 4 才是真跑不了：打出实际核数、退出 75 环境未就绪，不判红
ncpu=$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 0)
[ "$ncpu" -ge 4 ] || { echo "vp9_alloc_leak：③ 多线程分块路径要 ≥ 4 核，本机实际 ${ncpu} 核——环境未就绪"; exit 75; }
need_verdict '^vp9_alloc_leak: all green$' env DOTNET_PROCESSOR_COUNT=4 dotnet "$H/tests/vp9_alloc_leak/bin/Release/net10.0/Vp9AllocLeak.dll"
