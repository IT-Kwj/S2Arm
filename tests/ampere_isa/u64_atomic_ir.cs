// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// Maxwell / Ampere 64 位原子（RED / ATOM / ATOMG）的 64 位归约：严格解释实际发射的 IR，模拟 32 位字的全局内存；
// 期望按 PTX red / atom .u64 / .s64 语义独立算（Add 两字带进位、And / Or / Xor 两字分别），不调翻译器。
using System;
using System.Collections.Generic;
using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.Instructions;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;

static class Probe
{
    static int G(int r) => ((int)RegisterType.Gpr << 24) | r;

    static ulong MaxwellRed(RedOp op, AtomSize size, int ra, int rb, int offset, bool e) =>
        ((ulong)op << 23) | ((ulong)size << 20) | ((ulong)(uint)ra << 8) | (uint)rb |
        (((ulong)(uint)offset & 0xfffff) << 28) | (e ? 1UL << 48 : 0);

    static ulong MaxwellAtom(AtomOp op, AtomSize size, int rd, int ra, int rb, int offset, bool e) =>
        (uint)rd | ((ulong)(uint)ra << 8) | ((ulong)(uint)rb << 20) |
        (((ulong)(uint)offset & 0xfffff) << 28) | (e ? 1UL << 48 : 0) |
        ((ulong)size << 49) | ((ulong)op << 52);

    static (ulong Lo, ulong Hi) Ampere(uint opcode, params (int bit, ulong value)[] fields)
    {
        UInt128 v = opcode;
        foreach (var (bit, value) in fields) v |= (UInt128)value << bit;
        return ((ulong)v, (ulong)(v >> 64));
    }

    static (ulong Lo, ulong Hi) AmpereRed(AtomOp op, AtomSize size, int ra, int rb, int offset) =>
        Ampere(0x98e, (24, (ulong)ra), (32, (ulong)rb), (40, (ulong)(uint)offset & 0xffffff),
            (72, 1), (73, (ulong)size), (87, (ulong)op));

    static (ulong Lo, ulong Hi) AmpereAtomg(AtomOp op, AtomSize size, int rd, int ra, int rb, int offset) =>
        Ampere(0x3a8, (16, (ulong)rd), (24, (ulong)ra), (32, (ulong)rb), (40, (ulong)(uint)offset & 0xffffff),
            (72, 1), (73, (ulong)size), (81, 7), (87, (ulong)op));

    static (Dictionary<int, uint> Regs, Dictionary<ulong, uint> Mem, int Atomics) Run(
        InstOp op, Dictionary<int, uint> initRegs, Dictionary<ulong, uint> initMem)
    {
        var ctx = new EmitterContext { CurrOp = op };
        op.Emitter(ctx);
        var registers = new Dictionary<int, uint>();
        foreach (var kv in initRegs) registers[G(kv.Key)] = kv.Value;
        var mem = new Dictionary<ulong, uint>();
        foreach (var kv in initMem) mem[kv.Key] = kv.Value;
        var values = new Dictionary<Operand, uint>();
        int atomics = 0;
        uint Read(Operand x) => x.Type switch
        {
            OperandType.Constant => (uint)x.Value,
            OperandType.Register => registers[x.Value],
            OperandType.LocalVariable => values[x],
            _ => throw new Exception("unsupported operand " + x.Type)
        };
        foreach (var operation in ctx.GetOperations())
        {
            uint result = 0;
            switch (operation.Inst)
            {
                case Instruction.AtomicAdd:
                case Instruction.AtomicAnd:
                case Instruction.AtomicOr:
                case Instruction.AtomicXor:
                {
                    if (operation.StorageKind != StorageKind.GlobalMemory || operation.SourcesCount != 3)
                        throw new Exception($"atomic kind {operation.StorageKind} sources {operation.SourcesCount}");
                    ulong address = Read(operation.GetSource(0)) | (ulong)Read(operation.GetSource(1)) << 32;
                    if (!mem.TryGetValue(address, out uint old)) throw new Exception($"atomic at unexpected address {address:x}");
                    uint value = Read(operation.GetSource(2));
                    result = old;
                    mem[address] = operation.Inst switch
                    {
                        Instruction.AtomicAdd => old + value,
                        Instruction.AtomicAnd => old & value,
                        Instruction.AtomicOr => old | value,
                        _ => old ^ value
                    };
                    atomics++;
                    break;
                }
                case Instruction.Add:
                    result = Read(operation.GetSource(0)) + Read(operation.GetSource(1));
                    break;
                case Instruction.BitwiseAnd:
                    result = Read(operation.GetSource(0)) & Read(operation.GetSource(1));
                    break;
                case Instruction.BitwiseOr:
                    result = Read(operation.GetSource(0)) | Read(operation.GetSource(1));
                    break;
                case Instruction.BitwiseExclusiveOr:
                    result = Read(operation.GetSource(0)) ^ Read(operation.GetSource(1));
                    break;
                case Instruction.CompareLessU32:
                    result = Read(operation.GetSource(0)) < Read(operation.GetSource(1)) ? uint.MaxValue : 0;
                    break;
                case Instruction.ConditionalSelect:
                    result = Read(operation.GetSource(0)) != 0 ? Read(operation.GetSource(1)) : Read(operation.GetSource(2));
                    break;
                case Instruction.Copy:
                    result = Read(operation.GetSource(0));
                    break;
                default:
                    throw new Exception("unsupported instruction " + operation.Inst);
            }
            if (operation.Dest == null) continue;
            if (operation.Dest.Type == OperandType.Register) registers[operation.Dest.Value] = result;
            else values[operation.Dest] = result;
        }
        return (registers, mem, atomics);
    }

    static int _total, _bad;
    static void Check(string name, bool ok, string detail = "")
    {
        _total++;
        if (ok) return;
        _bad++;
        Console.WriteLine("FAIL " + name + (detail.Length > 0 ? ": " + detail : ""));
    }

    static void Main()
    {
        // ---- Maxwell RED / ATOM ----
        {
            // RED.E.ADD.U64 [R4:R5 + 0x10], R6:R7：低字相加进位到高字
            ulong raw = MaxwellRed(RedOp.Add, AtomSize.U64, 4, 6, 0x10, true);
            var regs = new Dictionary<int, uint> { [4] = 0x1000, [5] = 2, [6] = 5, [7] = 3 };
            var mem = new Dictionary<ulong, uint> { [0x2_00001010UL] = 0xfffffffe, [0x2_00001014UL] = 1 };
            var (_, outMem, atomics) = Run(new InstOp(0, raw, InstName.Red, InstEmit.Red, default), regs, mem);
            Check("Maxwell RED.ADD.U64 low+carry", atomics == 2 && outMem[0x2_00001010UL] == 3 && outMem[0x2_00001014UL] == 5,
                $"atomics {atomics} bytes {outMem[0x2_00001010UL]:x}/{outMem[0x2_00001014UL]:x}");
        }
        {
            // 低字 0xffffffff + 1 回绕，进位 1 加进高字；高字 0xffffffff + 5 + 1 再回绕到 5
            ulong raw = MaxwellRed(RedOp.Add, AtomSize.U64, 4, 6, 0x10, true);
            var regs = new Dictionary<int, uint> { [4] = 0x1000, [5] = 2, [6] = 1, [7] = 5 };
            var mem = new Dictionary<ulong, uint> { [0x2_00001010UL] = 0xffffffff, [0x2_00001014UL] = 0xffffffff };
            var (_, outMem, _) = Run(new InstOp(0, raw, InstName.Red, InstEmit.Red, default), regs, mem);
            Check("Maxwell RED.ADD.U64 u64 carry wrap", outMem[0x2_00001010UL] == 0 && outMem[0x2_00001014UL] == 5,
                $"bytes {outMem[0x2_00001010UL]:x}/{outMem[0x2_00001014UL]:x}");
        }
        {
            // 地址低字 + 偏移跨 4 GiB：两字地址都带进位
            ulong raw = MaxwellRed(RedOp.Add, AtomSize.U64, 4, 6, 0x20, true);
            var regs = new Dictionary<int, uint> { [4] = 0xfffffff0, [5] = 1, [6] = 2, [7] = 0 };
            var mem = new Dictionary<ulong, uint> { [0x2_00000010UL] = 7, [0x2_00000014UL] = 9 };
            var (_, outMem, _) = Run(new InstOp(0, raw, InstName.Red, InstEmit.Red, default), regs, mem);
            Check("Maxwell RED.ADD.U64 address carry", outMem[0x2_00000010UL] == 9 && outMem[0x2_00000014UL] == 9,
                $"bytes {outMem[0x2_00000010UL]:x}/{outMem[0x2_00000014UL]:x}");
        }
        foreach (var (name, op, valLo, valHi, wantLo, wantHi) in new[]
        {
            ("AND", RedOp.And, 0x0ff00ff0u, 0xffff0000u, 0x00f000f0u, 0x12340000u),
            ("OR", RedOp.Or, 0x0ff00ff0u, 0xffff0000u, 0xfff0fff0u, 0xffff5678u),
            ("XOR", RedOp.Xor, 0x0ff00ff0u, 0xffff0000u, 0xff00ff00u, 0xedcb5678u),
        })
        {
            ulong raw = MaxwellRed(op, AtomSize.U64, 4, 6, 0x10, true);
            var regs = new Dictionary<int, uint> { [4] = 0x1000, [5] = 2, [6] = valLo, [7] = valHi };
            var mem = new Dictionary<ulong, uint> { [0x2_00001010UL] = 0xf0f0f0f0u, [0x2_00001014UL] = 0x12345678u };
            var (_, outMem, atomics) = Run(new InstOp(0, raw, InstName.Red, InstEmit.Red, default), regs, mem);
            Check("Maxwell RED." + name + ".U64", atomics == 2 && outMem[0x2_00001010UL] == wantLo && outMem[0x2_00001014UL] == wantHi,
                $"atomics {atomics} bytes {outMem[0x2_00001010UL]:x}/{outMem[0x2_00001014UL]:x}");
        }
        {
            // ATOM.ADD.U64 Rd=R6/R7 与源 Rb=R6/R7 同号：两字都先读旧源，再写结果
            ulong raw = MaxwellAtom(AtomOp.Add, AtomSize.U64, 6, 4, 6, 0, true);
            var regs = new Dictionary<int, uint> { [4] = 0x1000, [5] = 2, [6] = 0xffffffff, [7] = 0x11 };
            var mem = new Dictionary<ulong, uint> { [0x2_00001000UL] = 0xfffffffe, [0x2_00001004UL] = 0x22 };
            var (outRegs, outMem, atomics) = Run(new InstOp(0, raw, InstName.Atom, InstEmit.Atom, default), regs, mem);
            Check("Maxwell ATOM.ADD.U64 result pair", atomics == 2 &&
                outRegs[G(6)] == 0xfffffffe && outRegs[G(7)] == 0x22 &&
                outMem[0x2_00001000UL] == 0xfffffffd && outMem[0x2_00001004UL] == 0x34,
                $"Rd {outRegs[G(6)]:x}/{outRegs[G(7)]:x} mem {outMem[0x2_00001000UL]:x}/{outMem[0x2_00001004UL]:x}");
        }
        {
            // 源是 RZ：值 0，内存不变；ATOM 结果仍是旧 64 位
            ulong raw = MaxwellAtom(AtomOp.Add, AtomSize.U64, 10, 4, 255, 0, true);
            var regs = new Dictionary<int, uint> { [4] = 0x1000, [5] = 2 };
            var mem = new Dictionary<ulong, uint> { [0x2_00001000UL] = 0x12345678, [0x2_00001004UL] = 0x9abcdef0 };
            var (outRegs, outMem, _) = Run(new InstOp(0, raw, InstName.Atom, InstEmit.Atom, default), regs, mem);
            Check("Maxwell ATOM.ADD.U64 RZ source", outRegs[G(10)] == 0x12345678 && outRegs[G(11)] == 0x9abcdef0 &&
                outMem[0x2_00001000UL] == 0x12345678 && outMem[0x2_00001004UL] == 0x9abcdef0,
                $"Rd {outRegs[G(10)]:x}/{outRegs[G(11)]:x}");
        }

        // ---- Ampere RED / ATOMG ----
        {
            var (lo, hi) = AmpereRed(AtomOp.Add, AtomSize.U64, 4, 6, 0x10);
            var regs = new Dictionary<int, uint> { [4] = 0x1000, [5] = 2, [6] = 0xffffffff, [7] = 3 };
            var mem = new Dictionary<ulong, uint> { [0x2_00001010UL] = 0xffffffff, [0x2_00001014UL] = 0 };
            var (_, outMem, atomics) = Run(new InstOp(0, lo, hi, InstName.Red, InstEmit.ARed, default), regs, mem);
            Check("Ampere RED.ADD.U64 carry", atomics == 2 && outMem[0x2_00001010UL] == 0xfffffffe && outMem[0x2_00001014UL] == 4,
                $"atomics {atomics} bytes {outMem[0x2_00001010UL]:x}/{outMem[0x2_00001014UL]:x}");
        }
        {
            var (lo, hi) = AmpereAtomg(AtomOp.Add, AtomSize.S64, 10, 4, 6, 0);
            var regs = new Dictionary<int, uint> { [4] = 0x1000, [5] = 2, [6] = 0xfffffffe, [7] = 0xffffffff };
            var mem = new Dictionary<ulong, uint> { [0x2_00001000UL] = 0x12345678, [0x2_00001004UL] = 0x87654321 };
            var (outRegs, outMem, atomics) = Run(new InstOp(0, lo, hi, InstName.Atom, InstEmit.AAtomg, default), regs, mem);
            Check("Ampere ATOMG.ADD.S64 result pair", atomics == 2 &&
                outRegs[G(10)] == 0x12345678 && outRegs[G(11)] == 0x87654321 &&
                outMem[0x2_00001000UL] == 0x12345676 && outMem[0x2_00001004UL] == 0x87654321,
                $"Rd {outRegs[G(10)]:x}/{outRegs[G(11)]:x} mem {outMem[0x2_00001000UL]:x}/{outMem[0x2_00001004UL]:x}");
        }
        {
            var (lo, hi) = AmpereRed(AtomOp.Add, AtomSize.U64, 4, 6, 0x20);
            var regs = new Dictionary<int, uint> { [4] = 0xfffffff0, [5] = 1, [6] = 2, [7] = 0 };
            var mem = new Dictionary<ulong, uint> { [0x2_00000010UL] = 7, [0x2_00000014UL] = 9 };
            var (_, outMem, _) = Run(new InstOp(0, lo, hi, InstName.Red, InstEmit.ARed, default), regs, mem);
            Check("Ampere RED.ADD.U64 address carry", outMem[0x2_00000010UL] == 9 && outMem[0x2_00000014UL] == 9,
                $"bytes {outMem[0x2_00000010UL]:x}/{outMem[0x2_00000014UL]:x}");
        }
        foreach (var (name, op, valLo, valHi, wantLo, wantHi) in new[]
        {
            ("AND", AtomOp.And, 0x0ff00ff0u, 0xffff0000u, 0x00f000f0u, 0x12340000u),
            ("OR", AtomOp.Or, 0x0ff00ff0u, 0xffff0000u, 0xfff0fff0u, 0xffff5678u),
            ("XOR", AtomOp.Xor, 0x0ff00ff0u, 0xffff0000u, 0xff00ff00u, 0xedcb5678u),
        })
        {
            var (lo, hi) = AmpereAtomg(op, AtomSize.U64, 10, 4, 6, 0);
            var regs = new Dictionary<int, uint> { [4] = 0x1000, [5] = 2, [6] = valLo, [7] = valHi };
            var mem = new Dictionary<ulong, uint> { [0x2_00001000UL] = 0xf0f0f0f0u, [0x2_00001004UL] = 0x12345678u };
            var (outRegs, outMem, atomics) = Run(new InstOp(0, lo, hi, InstName.Atom, InstEmit.AAtomg, default), regs, mem);
            Check("Ampere ATOMG." + name + ".U64", atomics == 2 &&
                outRegs[G(10)] == 0xf0f0f0f0u && outRegs[G(11)] == 0x12345678u &&
                outMem[0x2_00001000UL] == wantLo && outMem[0x2_00001004UL] == wantHi,
                $"Rd {outRegs[G(10)]:x}/{outRegs[G(11)]:x} mem {outMem[0x2_00001000UL]:x}/{outMem[0x2_00001004UL]:x}");
        }

        Console.WriteLine($"U64 atomic strict emitted IR: {_total - _bad}/{_total}; failures={_bad}; CPU only, no GPU execution");
        Environment.ExitCode = _bad == 0 ? 0 : 1;
    }
}
