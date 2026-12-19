#!/usr/bin/env bash
# 门禁覆盖：compat/tree/src/Ryujinx.Graphics.Nvdec.Vp9/Dsp/LoopFilterVector.cs compat/tree/src/Ryujinx.Graphics.Nvdec.Vp9/Dsp/LoopFilterScalar.cs tests/vp9_loop_filter_simd/*
# VP9 8 位环路滤波的跨平台向量路径（ARM64 走 AdvSimd）12 个入口必须与标量逐字节一致；非 ARM64 向量路径不启用、没有可比的：报环境未就绪退出 75（tests/lib/verdict.sh s2a_is_arm64）
set -euo pipefail
H=$(cd "$(dirname "$0")/.." && pwd -P)
. "$H/tests/lib/verdict.sh"   # 12-15 门禁洞：退出 0 还要见到测试程序自己的收尾行（0 用例 / Main 前退出判红）
P="$H/tests/vp9_loop_filter_simd/Vp9LoopFilterSimd.csproj"
export MSBUILDDISABLENODEREUSE=1
command -v dotnet >/dev/null || { echo 'missing .NET SDK' >&2; exit 75; }
s2a_is_arm64 || s2a_arm64_unready vp9_loop_filter_simd "环路滤波向量路径与标量逐字节对拍"
cd "$H/compat/tree"
dotnet build "$P" -c Release -m:1 -p:UseSharedCompilation=false --nologo -v q
need_verdict '^vp9_loop_filter_simd: all green \([1-9][0-9]* frames' dotnet "$H/tests/vp9_loop_filter_simd/bin/Release/net10.0/Vp9LoopFilterSimd.dll"
