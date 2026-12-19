#!/bin/bash
# Maxwell / Ampere 64 位原子（RED / ATOM / ATOMG）：严格解释实际发射的 IR、模拟 32 位字的全局内存，期望按 PTX .u64 / .s64 独立算（CPU 检查，不跑 GPU）。
# 门禁覆盖：compat/tree/src/Ryujinx.Graphics.Shader/Instructions/InstEmitMemory.cs compat/tree/src/Ryujinx.Graphics.Shader/Instructions/InstEmitAmpereMem.cs compat/tree/src/Ryujinx.Graphics.Shader/Instructions/InstEmit.cs compat/tree/src/Ryujinx.Graphics.Shader/Decoders/InstDecoders.cs compat/tree/src/Ryujinx.Graphics.Shader/Decoders/AmpereOp.cs tests/ampere_isa/u64_atomic_ir* tests/u64_atomic_ir_test.sh
set -u
H=$(cd "$(dirname "$0")/.." && pwd)
python3 "$H/tests/ampere_isa/u64_atomic_ir_test.py"
