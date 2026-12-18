#!/bin/bash
# 门禁显卡：共享（建 Metal 设备在本机显卡上跑、不按显示时钟判：取共享显卡锁，与按显示时钟判的独占步错开；11-20 读写锁）
# 门禁覆盖：compat/tree/src/Ryujinx.Graphics.Shader/Instructions/InstEmitAmpere* compat/tree/src/Ryujinx.Graphics.Shader/Instructions/InstEmitFloatArithmetic.cs compat/tree/src/Ryujinx.Graphics.Shader/Instructions/InstEmitMemory.cs compat/tree/src/Ryujinx.Graphics.Shader/Decoders/DecoderAmpere.cs compat/tree/src/Ryujinx.Graphics.Shader/Decoders/AmpereOp.cs graphics/tools/direct/dsh/* graphics/tools/direct/tests/dsh_cmp/* graphics/tools/direct/tests/dshfn.py graphics/nvn/gfx/nvn/nvn_tex.c graphics/nvn/gfx/nvn/nvn_tex.h tests/ampere_isa/* tests/ampere_isa_test.sh compat/tree/src/Ryujinx.Graphics.Shader/StructuredIr/SwitchFormation.cs compat/tree/src/Ryujinx.Graphics.Shader/StructuredIr/TailChainFlattening.cs compat/tree/src/Ryujinx.Graphics.Shader/CodeGen/Spirv/SpirvGenerator.cs
# Switch 2（Ampere）指令单测（约 30 秒，要 Metal）：bash tests/ampere_isa_test.sh
# 合成的 NVN2 片元着色器经出包同一条链（S2A.Dsh Compile，dsh_cmp --fn ampere_compile）翻成 MSL，在 GPU 上画 1 个像素读回，期望按公开规格手算（tests/ampere_isa/cases.py 文件头）。
# 负对照：DSH_CMP_DLL 指向改动前的翻译器跑同一批例，cases.py 里标「新」的例必须红；一维 TLD.LZ 另有 TBUF_FORM=fixed（宿主按固定 16384 列的行绑）越界例必须红（读数见 02_Ampere指令集_报告.md）。
[ "$(uname -s)" = Darwin ] && command -v xcrun > /dev/null || { echo "ampere_isa：要 macOS + Xcode（xcrun / Mac 框架 / Metal），本机 $(uname -s) 没跑（环境未就绪）"; exit 75; }   # 12-08 Linux 影子：需 Mac 声明
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d "${TMPDIR:-/tmp}/ampere_isa.XXXXXX"); trap 'rm -rf "$T"' EXIT
make -s -C "$H/graphics/dsx" -j"${S2A_CPU_GATE:-6}" "$H/build/dsx/libdsx.dylib" > "$T/make.log" 2>&1 || { echo "✗ libdsx.dylib 编不过：$(grep -m1 error "$T/make.log" | cut -c1-200)"; exit 1; }
xcrun clang -O1 -fobjc-arc -I"$H/graphics/nvn/gfx/nvn" -o "$T/frag_run" "$H/tests/ampere_isa/frag_run.m" "$H/graphics/nvn/gfx/nvn/nvn_tex.c" -framework Metal -framework Foundation > "$T/cc.log" 2>&1 || { echo "✗ frag_run 编不过：$(head -3 "$T/cc.log")"; exit 1; }
python3 "$H/tests/ampere_isa/cases.py" "$T/frag_run"; crc=$?
# fp32 非规格化数冲不冲零（tests/ampere_isa/denorm_probe.m 文件头）：按出包编译约定（relaxed）与另三种编法各编一份同一支核；每种都必须是「保留」或「冲零」之一（混了判红）。
#   S2A_EXPECT_DENORM=keep|flush 时还核成这台的已知行为（Apple M6 = keep）；不给只报读数
xcrun clang -O1 -fobjc-arc -o "$T/denorm_probe" "$H/tests/ampere_isa/denorm_probe.m" -framework Metal -framework Foundation > "$T/dp.log" 2>&1 || { echo "✗ denorm_probe 编不过：$(head -c 200 "$T/dp.log")"; exit 1; }
printf '#include <metal_stdlib>\nusing namespace metal;\nkernel void k(device const float *in [[buffer(0)]], device uint *out [[buffer(1)]]) { float x = in[0]; out[0] = x == 0.0f ? 1u : 0u; out[1] = as_type<uint>(x * in[1]); }\n' > "$T/dn.metal"
dbad=0
for f in "-fmetal-math-mode=relaxed" "-fmetal-math-mode=fast" "-fmetal-math-mode=relaxed -cl-denorms-are-zero" "-fdenormal-fp-math=preserve-sign"; do
  # shellcheck disable=SC2086
  xcrun -sdk macosx metal -c -w $f "$T/dn.metal" -o "$T/dn.air" && xcrun -sdk macosx metallib "$T/dn.air" -o "$T/dn.metallib" || { echo "✗ 非规格化探针编不过（${f}）"; dbad=1; continue; }
  r=$("$T/denorm_probe" "$T/dn.metallib"); rc=$?
  if [ $rc != 0 ] || { [ -n "${S2A_EXPECT_DENORM:-}" ] && [[ "$r" != *" ${S2A_EXPECT_DENORM}（"* ]]; }; then echo "✗ 非规格化（${f}）：${r}（期望 keep / flush 之一${S2A_EXPECT_DENORM:+，且为 $S2A_EXPECT_DENORM}）"; dbad=1; else echo "✓ 非规格化（${f}）：${r}"; fi
done
[ $dbad = 0 ] && exit $crc; exit 1

