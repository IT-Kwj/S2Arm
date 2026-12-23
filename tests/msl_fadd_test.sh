#!/bin/bash
# 门禁显卡：共享（建 Metal 设备在本机显卡上跑、不按显示时钟判：取共享显卡锁，与按显示时钟判的独占步错开）
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 本仓 SPIRV-Cross 第二处改动（spirv_msl.cpp S2A-FADD）：整数字上的浮点原子加（翻译器 AtomicAddF32 → OpAtomicFAddEXT 经 uint 指针）发 spvS2AFAddBits。
#   ① 进程内（本仓源码）MSL：两处调用分别走 device / threadgroup 版辅助函数，Mac 走原生 atomic_float（按 macOS 部署目标宏判）
#   ② 同一份 MSL 按正式出库参数编得过 macOS 和 iOS（iOS 走 CAS 循环那支）
#   ②b 编出的 AIR：Mac 有原生浮点加（air.atomic.global.add.f32），iOS 没有。只看 MSL 文本和 ③ 的和查不出 Mac 悄悄退回 CAS 循环（12-23：编译器不定义 __METAL_MACOS__）
#   ③ GPU（本机 Mac）：256 组 × 64 线程各加 1.0，设备字 = 16384.0、每组共享字 = 64.0（手算，不跑被测实现推期望）
#   ③c iOS 走的 CAS 循环那支在本机 GPU 上算得同样对：同一份 MSL 按 macOS 编、去掉 macOS 部署目标宏（-U）→ 编出的就是 iOS 那支
#      （AIR 不带原生浮点加为证），跑同一个核，期望同 ③。iOS 上这 12 键产物变了（少一层包装）但仍是 CAS，语义以此为证
#   ④ 命令行版（Windows 随包，spvc_inproc.py cli）是上游原样：同一份 SPIR-V 出的 MSL 不带 spvS2AFAddBits
# 反证：把 spvS2AFAddBits 的 Mac 分支改成 v * 0 → ③ 红；CAS 那支改成只写不比 → ③c 红；upstream_msl 不去标记段 → ④ 红
# 门禁只看：graphics/third_party/spirv_cross/spirv_msl.cpp tests/msl_fadd/* tests/msl_fadd_test.sh translator/spvc_inproc.py
set -u
R=$(cd "$(dirname "$0")/.." && pwd)
PY=${S2A_PY:-${PY:-$HOME/.s2arm/venv/bin/python3}}
for t in spirv-as xcrun clang; do command -v $t > /dev/null || { echo "缺 ${t}，本机做不了"; exit 75; }; done
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
bad=0; ck() { if [ "${2:-}" = 1 ]; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
MATH=(-fmetal-math-mode=relaxed -fpreserve-invariance)
XC=(--msl --msl-version 30100 --msl-decoration-binding)
spirv-as --target-env vulkan1.1 "$R/tests/msl_fadd/t.spvasm" -o "$T/t.spv" || { echo "不通 测试着色器汇编不出"; exit 1; }
(cd "$R/translator" && "$PY" -c "import spvc_inproc, sys; r = spvc_inproc.run(sys.argv[1:]); sys.exit(r.returncode)" "${XC[@]}" "$T/t.spv" --output "$T/new.metal") || { echo "不通 进程内 spirv-cross 失败"; exit 1; }
nd=$(grep -c 'spvS2AFAddBits((device uint\*)' "$T/new.metal"); nt=$(grep -c 'spvS2AFAddBits((threadgroup uint\*)' "$T/new.metal"); nm=$(grep -c 'atomic_fetch_add_explicit((device atomic_float\*)p' "$T/new.metal")
ck "① 进程内 MSL：设备调用 $nd 处、共享调用 $nt 处、Mac 原生浮点原子 $nm 处" $([ "$nd" = 1 ] && [ "$nt" = 1 ] && [ "$nm" = 1 ] && echo 1)
xcrun -sdk macosx metal "${MATH[@]}" -c "$T/new.metal" -o "$T/mac.air" 2> "$T/mac.err" && xcrun -sdk macosx metallib "$T/mac.air" -o "$T/mac.metallib"; okm=$?
xcrun -sdk iphoneos metal -mios-version-min=18.0 "${MATH[@]}" -c "$T/new.metal" -o "$T/ios.air" 2> "$T/ios.err"; oki=$?
[ $okm = 0 ] || cat "$T/mac.err"; [ $oki = 0 ] || cat "$T/ios.err"
ck "② 编得过 macOS 与 iOS" $([ $okm = 0 ] && [ $oki = 0 ] && echo 1)
am=$(grep -ac 'air\.atomic\.global\.add\.f32' "$T/mac.air"); ai=$(grep -ac 'air\.atomic\.global\.add\.f32' "$T/ios.air")
ck "②b Mac 产物带原生浮点加、iOS 产物不带" $([ "${am:-0}" -gt 0 ] && [ "${ai:-1}" = 0 ] && echo 1)
clang -fobjc-arc -O2 -framework Metal -framework Foundation "$R/tests/msl_fadd/run.m" -o "$T/run" || { echo "缺 Metal 编译环境，本机做不了"; exit 75; }
out=$("$T/run" "$T/mac.metallib"); rc=$?; echo "$out"
ck "③ GPU：设备字与每组共享字的和都对" $([ $rc = 0 ] && echo 1)
xcrun -sdk macosx metal "${MATH[@]}" -U__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__ -c "$T/new.metal" -o "$T/cas.air" 2> "$T/cas.err" && xcrun -sdk macosx metallib "$T/cas.air" -o "$T/cas.metallib"; okc=$?
[ $okc = 0 ] || cat "$T/cas.err"; ac=$(grep -ac 'air\.atomic\.global\.add\.f32' "$T/cas.air" 2> /dev/null)
out=$([ $okc = 0 ] && "$T/run" "$T/cas.metallib"); rcc=$?; echo "${out}"
ck "③c iOS 那支（CAS 循环，AIR 原生浮点加 ${ac:-?} 处）在本机 GPU 上和同 ③" $([ $okc = 0 ] && [ "${ac:-1}" = 0 ] && [ $rcc = 0 ] && echo 1)
CLI=$(cd "$R/translator" && "$PY" spvc_inproc.py cli) || { echo "不通 命令行版编不出"; exit 1; }
"$CLI" "${XC[@]}" "$T/t.spv" --output "$T/cli.metal" 2> /dev/null
ck "④ 命令行版（上游原样）不带 spvS2AFAddBits" $(! grep -q spvS2AFAddBits "$T/cli.metal" 2> /dev/null && echo 1)
exit $bad
