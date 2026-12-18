#!/bin/bash
# 上屏类测试的只编只链（12-17）：present_residency / fps_limit 两套按真实显示时钟判、合入后每晚跑，
#   编译 / 链接这类确定性核对不该跟着挪到合入后（10-25 前端加源文件、12-12 前端加框架，两次都是链接红、合入后才发现）。
#   这里只做三件：生产 Widen 构建 → t_present_residency 只编只链 → t_fps_limit 只编只链；不起窗口、不碰显卡。
#   画面设置矩阵的只编 + 链接闭包核对在 tests/present_settings_env_test.sh（合入前单测）。
# bash graphics/nvn/tests/t_present_build.sh [输出目录]   缺省 build/tests/present-build（与 present_residency 的目录分开，整份钩子里两项并存不互踩）
set -uo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
cd "$root" || exit 1
out=${1:-build/tests/present-build}
[[ "$out" = /* ]] || out="$root/$out"
widen_build="$out/deps"; widen_target="$widen_build/tests/nvn/widen/S2Arm.Gfx.Widen.dylib"
bad=0
# step <名> <命令…>：日志进 $out/<名>.log，退出码落 $out/<名>.rc；两项链接互不依赖、输出目录分开（生成物都在各自 OUT/gen 下），并行跑
step() { local name=$1 s=$SECONDS r; shift; "$@" > "$out/$name.log" 2>&1; r=$?; echo "$r $((SECONDS - s))" > "$out/$name.rc"; return "$r"; }
report() { local name=$1 r t; read -r r t < "$out/$name.rc" || { r=125; t=?; }
  if [ "$r" = 0 ]; then printf 'PASS %s（%s 秒）\n' "$name" "$t"
  else printf 'FAIL %s（退出 %s，%s 秒，日志 %s）\n' "$name" "$r" "$t" "$out/$name.log"; tail -20 "$out/$name.log"; bad=$((bad + 1)); fi; }
mkdir -p "$out"; rm -f "$out"/*.rc
step widen make -s -j1 S2A_CS=0 BUILD="${widen_build#"$root"/}" "${widen_target#"$root"/}"; report widen
if [ "$bad" = 0 ]; then
  step residency env PRESENT_RESIDENCY_BUILD_ONLY=1 PRESENT_RESIDENCY_BUILD="$out/residency" PRESENT_WIDEN_LIB="$widen_target" \
    bash graphics/nvn/tests/t_present_residency.sh &
  step fps_limit env FPS_BUILD_ONLY=1 FPS_HIGH_REFRESH=0 FPS_LIMIT_BUILD="$out/fps-limit" FPS_WIDEN_LIB="$widen_target" \
    bash graphics/nvn/tests/t_fps_limit.sh &
  wait
  report residency; report fps_limit
  [ -x "$out/residency/t_present_residency" ] || { echo "FAIL residency 没产出 $out/residency/t_present_residency"; bad=$((bad + 1)); }
  [ -x "$out/fps-limit/t_fps_limit" ] || { echo "FAIL fps_limit 没产出 $out/fps-limit/t_fps_limit"; bad=$((bad + 1)); }
fi
printf 'present build: %s（Widen / 上屏驻留 / 帧率上限 只编只链）\n' "$([ "$bad" = 0 ] && echo '3/3 通过' || echo "$bad 项不通")"
[ "$bad" = 0 ]
