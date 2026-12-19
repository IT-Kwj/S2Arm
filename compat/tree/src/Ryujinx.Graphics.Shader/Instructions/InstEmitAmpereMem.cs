// Ported from the upstream reference port (MIT), dm/third_party/ryujinx/src/Ryujinx.Graphics.Shader/Instructions/InstEmitAmpereMem.cs
// at 0a759de7 (Ampere frontend: d3995ca4, a7bd05f4, fdb3710d, 5251763d, c4b0618c, 4de40e62, c8521eeb, 0a759de7); S2Arm keeps it unchanged except where its patch says; synced with 777a5f6c (03d92a9f, 3fe755a2, 641d1480, c94ce657, 1d4b8e82)
using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using System.Collections.Generic;
using System.Numerics;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitAluHelper;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    // Ampere attribute, memory and texture instructions. Field positions: Mesa NAK sm70_encode.rs (OpIpa, OpALd, OpASt, OpLd, OpSt, OpAtom, OpTex ...).
    static partial class InstEmit
    {
        public static void RegisterAmpereMemory(AmpereRegistrar x)
        {
            const InstProps N = InstProps.None;

            x(AmpereOpcodes.Ipa, InstName.Ipa, AIpa, N);
            x(AmpereOpcodes.IpaIdx, InstName.Ipa, AIpa, N);
            x(AmpereOpcodes.Ald, InstName.Ald, AAld, N);
            x(AmpereOpcodes.Ast, InstName.Ast, AAst, N, writesRd: false);

            x(0x981, InstName.Ldg, ALdg, N);
            x(0x381, InstName.Ldg, ALdg, N);
            x(0xf8c, InstName.Atoms, AAtoms, N);
            x(0x986, InstName.Stg, AStg, N, writesRd: false);
            x(0x386, InstName.Stg, AStg, N, writesRd: false);
            x(0x98e, InstName.Red, ARed, N, writesRd: false);
            x(0x9a8, InstName.Atom, AAtomg, N);
            x(0x3a8, InstName.Atom, AAtomg, N);
            x(0x3a9, InstName.Atom, AAtomgCas, N);
            x(AmpereOpcodes.Ldl, InstName.Ldl, ALdLocalShared, N);
            x(0x984, InstName.Lds, ALdLocalShared, N);
            x(0x387, InstName.Stl, AStLocalShared, N, writesRd: false);
            x(0x987, InstName.Stl, AStLocalShared, N, writesRd: false);
            x(0x388, InstName.Sts, AStLocalShared, N, writesRd: false);
            x(0x988, InstName.Sts, AStLocalShared, N, writesRd: false);
            x(0x38c, InstName.Atoms, AAtoms, N);
            x(0x38d, InstName.Atoms, AAtomsCas, N);
            x(0x992, InstName.Membar, AMembar, N, writesRd: false);
            x(0x9ab, InstName.Membar, AErrbar, N, writesRd: false);

            x(0xb60, InstName.Tex, ATex, InstProps.Tex);
            x(0x361, InstName.Tex, ATex, InstProps.Tex);
            x(0x364, InstName.Tld4, ATex, InstProps.Tex);
            x(0x367, InstName.Tld, ATex, InstProps.Tex);
            x(0xf60, InstName.Tex, ATex, InstProps.Tex);
            x(0xf63, InstName.Tld4, ATex, InstProps.Tex);
            x(0xf6c, InstName.Txd, ATex, InstProps.Tex);
            x(0xf69, InstName.Tmml, ATex, InstProps.Tex);
            x(0x36a, InstName.Tmml, ATex, InstProps.Tex);
            x(0xb66, InstName.Tld, ATex, InstProps.Tex);
            x(0xb63, InstName.Tld4, ATex, InstProps.Tex);
            x(0xb69, InstName.Tmml, ATex, InstProps.Tex);
            x(0xb6c, InstName.Txd, ATex, InstProps.Tex);
            x(0xb6f, InstName.Txq, ATxq, InstProps.Tex);
            x(0x370, InstName.Txq, ATxq, InstProps.Tex);
            // S2Arm: handle-in-register forms of the instructions above (0400DDB020648000's 168 shaders, #2049: 100 refused, 91 of them compute). 0xf66 / 0xf6f are
            // TLD / TXQ with the handle in a uniform register at 40..46 (as 0xf60 / 0xf63 / 0xf6c / 0xf69); 0x36d is TXD with the handle in a register (as 0x361 ...,
            // but first in the first source block: Mesa NAK nak_nir_lower_tex puts a TXD's handle in src0, every other op's in src1). The surface instructions less
            // 0x1ff (0x998 / 0x99a SULD, 0x99c / 0x99e SUST, 0x394 SUATOM, 0x3a0 SURED) take the handle in a register at 64..71, 40..59 clear (CuAssembler's sm_86
            // SULD_R_ARI_R / SUST_ARI_R_R samples; the game's 74 encodings).
            x(0xf66, InstName.Tld, ATex, InstProps.Tex);
            x(0x36d, InstName.Txd, ATex, InstProps.Tex);
            x(0xf6f, InstName.Txq, ATxq, InstProps.Tex);
            x(0xb97, InstName.Suld, ASurface, N);
            x(0xb99, InstName.Suld, ASurface, N);
            x(0xb9b, InstName.Sust, ASurface, N, writesRd: false);
            x(0xb9d, InstName.Sust, ASurface, N, writesRd: false);
            x(0x998, InstName.Suld, ASurface, N);
            x(0x99a, InstName.Suld, ASurface, N);
            x(0x99c, InstName.Sust, ASurface, N, writesRd: false);
            x(0x99e, InstName.Sust, ASurface, N, writesRd: false);
            x(0x593, InstName.Suatom, ASuatom, N);
            x(0x59f, InstName.Sured, ASured, N, writesRd: false);
            x(0x394, InstName.Suatom, ASuatom, N);
            x(0x3a0, InstName.Sured, ASured, N, writesRd: false);
            x(0xb1d, InstName.Bar, ABar, N, writesRd: false);
        }

        // ---- attributes ----

        // IPA Rd, a[addr] (0x326) or a[URa + addr] (0x526, the index a uniform register at 24..30): addr 64..72 in words, sample location 76..78 (default,
        // centroid, offset), frequency 78..80 (pass, constant, state). Like Maxwell's IPA.PASS, a perspective attribute is read divided by w: the shader
        // multiplies by 1 / a[0x7c] itself.
        public static void AIpa(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int addr = x.Bits(64, 72) << 2;

            if (x.Bits(76, 78) == 2)
            {
                throw AFail(context, "IPA at an offset");
            }

            Operand idxAddress = null;

            if (x.Opcode == AmpereOpcodes.IpaIdx)
            {
                idxAddress = context.IAdd(Register(x.Bits(24, 30), RegisterType.Uniform), Const(addr));
            }

            IpaOp ipaOp = x.Bits(78, 80) == 1 ? IpaOp.Constant : IpaOp.Pass;

            EmitIpa(context, idxAddress, addr, ipaOp, RegisterConsts.RegisterZeroIndex, false, x.Rd);
        }

        // Geometry and tessellation stages. OUT (opcode 0x124 in the ALU forms): Rd = the new output handle, Ra the old, the stream in the second source; 78..80 emit (1),
        // cut (2) or both, none being OUTFINAL. ISBERD Rd, [Ra]: the stage buffer entry of a vertex, which only ALD reads: Ra passes through, as on Maxwell. A geometry shader
        // that ends its output through an exit stub sets it up first: LEPC R, R + offset → 0x357 installs it as the address EXIT continues at, and the stub runs OUTFINAL
        // and 0x957 before its own EXIT. Per thread, with no output to finish, EXIT just ends the invocation: LEPC writes its own address (only the stub setup reads it),
        // and 0x357 and 0x957 do nothing (Donkey Kong Bananza's geometry shader 5d537f7630ec3671, which writes its primitives to memory with ATOMG / STG and emits none)
        public static void RegisterAmpereGeometry(AmpereAluRegistrar alu, AmpereRegistrar x)
        {
            const InstProps N = InstProps.None;

            alu(0x124, InstName.Out, AOut);
            x(0x923, InstName.Isberd, AIsberd, N);
            x(0x927, InstName.Ast, AStageOut, N, writesRd: false);
            x(0x34e, InstName.Lepc, ALepc, N);
            x(0x357, InstName.Nop, ANop, N, writesRd: false);
            x(0x957, InstName.Nop, ANop, N, writesRd: false);
        }

        public static void AOut(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int type = x.Bits(78, 80);

            if (type != 0)
            {
                EmitOut(context, (type & 1) != 0, (type & 2) != 0);
            }

            if (x.Rd < RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(x.Rd, RegisterType.Gpr), AGpr(x.Ra));
            }
        }

        public static void AIsberd(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            int[] stage = context.TranslatorContext.GpuAccessor.QueryAmpereStageMemory();

            if (stage != null)
            {
                // A task or mesh shader's stage memory (QueryAmpereStageMemory). Mode 0x78: its workgroup's number; 0x38: a word of the payload its task wrote, [Ra + offset];
                // S2Arm 11-05: 0xb8, a word of its own outputs, where 0x927 mode 0xb8 writes them ([Ra + offset] from stage[2]): Zelda: Ocarina of Time's task shader 5d3a096025e375a1
                // stores a payload word at +0x10 and reads it straight back
                int mode = x.Bits(72, 80);

                if (mode != 0x78 && mode != 0x38 && mode != 0xb8)
                {
                    throw AFail(context, $"ISBERD mode {mode:x2} in a task or mesh shader");
                }

                Operand addr = mode == 0x78 ? Const(stage[0]) : context.IAdd(AGpr(x.Ra), Const((mode == 0xb8 ? stage[2] : stage[1]) + (int)x.SignedField(40, 64)));
                EmitLoad(context, StorageKind.SharedMemory, LsSize2.B32, addr, x.Rd, 0);
                return;
            }

            if (x.Rd < RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(x.Rd, RegisterType.Gpr), AGpr(x.Ra));
            }
        }

        // Task and mesh shaders' stage output (0x927), [Ra + offset], Rb, mode 72..79: 0xb8 a word of the task's payload; 0xf8 a word of a mesh shader's attributes (each component
        // 0x80 bytes for 32 vertices or primitives); 0x88 the primitive count byte, 0x80 a primitive index byte. Bytes go through the shared memory's byte store, a compare-and-swap
        // on the word (SharedStoreSmallIntCas), since neighbouring threads write neighbouring bytes. A mesh workgroup of 32 threads is one warp on the console, all at the same
        // instruction, so the zero count each thread writes first (Mario Kart World: at its start) cannot pass the count one thread writes later; Metal's threads run in no such step,
        // and the stage memory starts at zero (dmsh_meshstage.py), so that store is left out
        public static void AStageOut(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int[] stage = context.TranslatorContext.GpuAccessor.QueryAmpereStageMemory();
            int mode = x.Bits(72, 80);

            if (stage == null || (mode != 0xb8 && mode != 0xf8 && mode != 0x88 && mode != 0x80))
            {
                throw AFail(context, $"stage output store mode {mode:x2} outside a task or mesh shader");
            }

            if (mode == 0x88 && x.Rb == RegisterConsts.RegisterZeroIndex)
            {
                return;
            }

            bool word = mode == 0xb8 || mode == 0xf8;
            Operand addr = context.IAdd(AGpr(x.Ra), Const((word ? stage[2] : stage[3]) + (int)x.SignedField(40, 64)));
            EmitStore(context, StorageKind.SharedMemory, word ? LsSize2.B32 : LsSize2.U8, addr, x.Rb, 0);
        }

        public static void ALepc(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            if (x.Rd < RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(x.Rd, RegisterType.Gpr), Const((int)context.CurrOp.Address));
            }

            if (x.Rd + 1 < RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(x.Rd + 1, RegisterType.Gpr), Const(0));
            }
        }

        // ALD Rd, a[Ra + addr], vtx: addr 40..50, vertex 32..40, count - 1 74..76, patch 76, physical (Ra the whole address) 77, output 79
        public static void AAld(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            if (!x.Bit(77) && x.Ra != RegisterConsts.RegisterZeroIndex)
            {
                throw AFail(context, "ALD with an offset register and an address");
            }

            EmitAld(context, x.Rd, x.Ra, x.Rb, x.Bits(40, 50), x.Bits(74, 76), x.Bit(76), x.Bit(79), x.Bit(77));
        }

        // AST a[Ra + addr], data (32..40), vtx (64..72)
        public static void AAst(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            if (!x.Bit(77) && x.Ra != RegisterConsts.RegisterZeroIndex)
            {
                throw AFail(context, "AST with an offset register and an address");
            }

            EmitAst(context, x.Ra, x.Rb, x.Bits(40, 50), x.Bits(74, 76), x.Bit(76), x.Bit(77));
        }

        // ---- global memory ----

        // The 64-bit address of a global access: Ra (a pair with bit raPairBit, else 32 bits) plus a uniform register pair at urLo (a pair with bit 72) in
        // the uniform form (bit 91), plus the signed offset (40..64). The low word stays (UR + Ra + offset), the form Ryujinx's global-to-storage pass
        // traces back to a storage buffer table entry in c[0].
        private static (Operand Low, Operand High) AGlobalAddress(EmitterContext context, AmpereOp x, int raPairBit, int urLo, int extraOffset)
        {
            bool uniformForm = x.Bit(91);
            bool raPair = uniformForm ? x.Bit(raPairBit) : x.Bit(72);
            int offset = (int)x.SignedField(40, 64) + extraOffset;

            Operand lo = Register(x.Ra, RegisterType.Gpr);
            Operand hi = raPair && x.Ra != RegisterConsts.RegisterZeroIndex ? Register(x.Ra + 1, RegisterType.Gpr) : Const(0);

            if (uniformForm)
            {
                int ur = x.Bits(urLo, urLo + 6);

                if (ur != RegisterConsts.UniformZeroIndex)
                {
                    Operand uLo = Register(ur, RegisterType.Uniform);
                    Operand uHi = x.Bit(72) ? Register(ur + 1, RegisterType.Uniform) : Const(0);

                    Operand sum = context.IAdd(uLo, lo);
                    Operand carry = context.ConditionalSelect(context.ICompareLessUnsigned(sum, uLo), Const(1), Const(0));

                    hi = context.IAdd(context.IAdd(uHi, hi), carry);
                    lo = sum;
                }
            }

            if (offset != 0)
            {
                Operand sum = context.IAdd(lo, Const(offset));
                Operand carry = offset > 0
                    ? context.ConditionalSelect(context.ICompareLessUnsigned(sum, lo), Const(1), Const(0))
                    : context.ConditionalSelect(context.ICompareGreaterUnsigned(sum, lo), Const(-1), Const(0));

                hi = context.IAdd(hi, carry);
                lo = sum;
            }

            return (lo, hi);
        }

        // LDG Rd, [Ra + UR + offset]: size 73..76; the uniform form (0x981) loads only where its predicate (64..67, stored as 7 - P; 67 inverts) holds,
        // and is zero elsewhere
        public static void ALdg(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            LsSize size = (LsSize)x.Bits(73, 76);
            int count = GetVectorCount(size);
            StorageKind storageKind = GetStorageKind(size);

            Operand pred = null;

            if (x.Opcode == 0x981)
            {
                int p = 7 - x.Bits(64, 67);

                if (p != RegisterConsts.PredicateTrueIndex || x.Bit(67))
                {
                    Operand pr = Register(p, RegisterType.Predicate);
                    pred = x.Bit(67) ? context.BitwiseNot(pr) : pr;
                }
            }

            // The address is read once, before any result is written, the zeros of a false predicate too: the destination may be the address register (LDG.128 R0, [R0.64]).
            // S2Arm（上游参考实现（MIT）9507c221c）：原先谓词为假先写 0、再算地址，LDG.P R5, [R5 + UR4]（虚幻 5.4 带界检查读场景数据）就从表头读，所有实例都拿到第一个的变换。
            // 地址挪到写 0 之前；只有地址就是寄存器本身（偏移 0、无统一寄存器）时才抄一份（加了偏移的已是算好的局部量），不给地址链多插复制，GlobalToStorage 照旧认得出基址
            (Operand[] los, Operand[] his) = (new Operand[count], new Operand[count]);

            for (int index = 0; index < count; index++)
            {
                (Operand lo, Operand hi) = AGlobalAddress(context, x, 90, 32, index * 4);
                (los[index], his[index]) = (pred != null && lo.Type == OperandType.Register ? context.Copy(lo) : lo, pred != null && hi.Type == OperandType.Register ? context.Copy(hi) : hi);
            }

            Operand lblSkip = null;

            if (pred != null)
            {
                for (int index = 0; index < count && x.Rd + index < RegisterConsts.RegisterZeroIndex; index++)
                {
                    context.Copy(Register(x.Rd + index, RegisterType.Gpr), Const(0));
                }

                lblSkip = Label();
                context.BranchIfFalse(lblSkip, pred);
            }

            Operation first = null;

            for (int index = 0; index < count; index++)
            {
                if (x.Rd + index >= RegisterConsts.RegisterZeroIndex)
                {
                    break;
                }

                Operand value = context.Load(storageKind, los[index], his[index]);
                NoteVectorWord(context, ref first, (Operation)value.AsgOp);
                context.Copy(Register(x.Rd + index, RegisterType.Gpr), value);
            }

            if (lblSkip != null)
            {
                context.MarkLabel(lblSkip);
            }
        }

        // STG [Ra + UR + offset], Rb: UR at 64 in the uniform form (0x986)
        public static void AStg(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            LsSize size = (LsSize)x.Bits(73, 76);

            if (size > LsSize.B128)
            {
                throw AFail(context, $"STG size {size}");
            }

            int count = GetVectorCount(size);
            StorageKind storageKind = GetStorageKind(size);

            Operation first = null;

            for (int index = 0; index < count; index++)
            {
                bool isRz = x.Rb + index >= RegisterConsts.RegisterZeroIndex;
                Operand value = isRz ? Const(0) : Register(x.Rb + index, RegisterType.Gpr);

                (Operand lo, Operand hi) = AGlobalAddress(context, x, 90, 64, index * 4);

                Operation store = new(Instruction.Store, storageKind, null, lo, hi, value);
                context.Add(store);
                NoteVectorWord(context, ref first, store);
            }
        }

        // S2Arm（11-07）：a later word of one LDG / STG .64 / .128 is noted with its first word (ResourceManager.RawVectorHeads): the access is naturally aligned, so GlobalToStorage's raw
        // pool table path looks only the first word's entry up
        private static void NoteVectorWord(EmitterContext context, ref Operation first, Operation word)
        {
            if (first == null)
            {
                first = word;
            }
            else
            {
                context.ResourceManager.RawVectorHeads[word] = first;
            }
        }

        // RED [Ra + UR + offset], Rb: type 73..76, operation 87..90
        public static void ARed(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (Operand lo, Operand hi) = AGlobalAddress(context, x, 90, 64, 0);
            AtomOp op = (AtomOp)x.Bits(87, 90);
            AtomSize size = (AtomSize)x.Bits(73, 76);

            if (Is64BitAtomic(size))
            {
                EmitAtomicOp64(context, StorageKind.GlobalMemory, op, size, lo, hi, AGpr(x.Rb), AGpr(x.Rb + 1));
                return;
            }

            EmitAtomicOp(context, StorageKind.GlobalMemory, op, size, lo, hi, Register(x.Rb, RegisterType.Gpr));
        }

        // S2Arm 11-04: ATOMG.CAS Rd, [Ra + offset], Rb, Rc (0x3a9; Zelda: Ocarina of Time's compute shaders, 6 of 41,470): compare-and-swap on global memory, the compare value in Rb (32..40),
        // the new one in Rc (64..72), Rd the old value (PTX atom.global.cas; fields: ATOMG's, as pokopia-recomp's disassembler reads 0x1a9 (SPDX MIT, checked against nvdisasm): .E 72 the
        // address a register pair, type 73..76, the predicate destination 81). Only the 32-bit form with no predicate destination and no uniform register is taken (every one seen);
        // the others (64-bit types 73..76 >= 2 hold a pair in Rb / Rc, a predicate whose meaning no source gives, a uniform-register address) stop here
        public static void AAtomgCas(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            if (x.Bit(91) || x.Bits(73, 76) > 1 || x.Bits(81, 84) != RegisterConsts.PredicateTrueIndex)
            {
                throw AFail(context, "ATOMG.CAS other than 32-bit with no predicate destination and no uniform register");
            }

            (Operand lo, Operand hi) = AGlobalAddress(context, x, 70, 64, 0);
            Operand expected = x.Rb >= RegisterConsts.RegisterZeroIndex ? Const(0) : Register(x.Rb, RegisterType.Gpr);
            Operand value = x.Rc >= RegisterConsts.RegisterZeroIndex ? Const(0) : Register(x.Rc, RegisterType.Gpr);

            ASet(context, x, context.AtomicCompareAndSwap(StorageKind.GlobalMemory, lo, hi, expected, value));
        }

        // ATOMG Rd, [Ra + UR + offset], Rb: operation 87..91; the uniform form keeps Ra's pair bit at 70
        public static void AAtomg(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (Operand lo, Operand hi) = AGlobalAddress(context, x, 70, 64, 0);
            AtomOp op = (AtomOp)x.Bits(87, 91);
            AtomSize size = (AtomSize)x.Bits(73, 76);

            if (Is64BitAtomic(size))
            {
                (Operand resLow, Operand resHigh) = EmitAtomicOp64(context, StorageKind.GlobalMemory, op, size, lo, hi, AGpr(x.Rb), AGpr(x.Rb + 1));
                ASetPair(context, x.Rd, resLow, resHigh);
                return;
            }

            Operand res = EmitAtomicOp(context, StorageKind.GlobalMemory, op, size, lo, hi, Register(x.Rb, RegisterType.Gpr));

            ASet(context, x, res);
        }

        // MEMBAR: the order of this thread's memory operations
        public static void AMembar(EmitterContext context)
        {
            context.MemoryBarrier();
        }

        // ERRBAR, after a MEMBAR: waits for errors of earlier memory operations to be reported, which here is nothing to do
        public static void AErrbar(EmitterContext context)
        {
        }

        // ATOMS.CAS Rd, [Ra + offset], Rb (expected), Rc (new value): Rd = 1 when the swap happened, not the old value (Fire Emblem Fortune's Weave's only use is a retry loop for a float add that repeats until Rd == 1).
        // Only the 32-bit form (operation 3 at 87..91, size 0) occurs
        public static void AAtomsCas(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            Operand ra = x.Ra >= RegisterConsts.RegisterZeroIndex ? Const(0) : AStride(context, x, Register(x.Ra, RegisterType.Gpr));
            Operand offset = context.ShiftRightU32(context.IAdd(ra, Const((int)x.SignedField(40, 64))), Const(2));
            Operand expected = context.Copy(x.Rb >= RegisterConsts.RegisterZeroIndex ? Const(0) : Register(x.Rb, RegisterType.Gpr));
            Operand value = x.Rc >= RegisterConsts.RegisterZeroIndex ? Const(0) : Register(x.Rc, RegisterType.Gpr);
            Operand old = context.AtomicCompareAndSwap(StorageKind.SharedMemory, Const(context.ResourceManager.SharedMemoryId), offset, expected, value);

            ASet(context, x, context.ConditionalSelect(context.ICompareEqual(old, expected), Const(1), Const(0)));
        }

        // ---- local and shared memory ----

        // A shared or local address register's stride, bits 78..79: it counts elements of 1, 4, 8 or 16 bytes (Fire Emblem Fortune's Weave has 1 on all its 32-bit and 2 on all its 64-bit accesses with a
        // register, whose code bounds that register by the element count). The field is a scale, not the access size: Pokemon Pokopia has 3 on 3,312 shared accesses of 4, 8 and 16 bytes
        private static Operand AStride(EmitterContext context, AmpereOp x, Operand ra)
        {
            int stride = x.Bits(78, 80);

            return stride == 0 ? ra : context.ShiftLeft(ra, Const(stride + 1));
        }

        // The 32-bit address of a local / shared access: Ra by its stride, plus the uniform register (at urLo in the uniform form, bit 91). LDSM keeps its mode in the stride's bits, so it passes
        // stride: false: scaled by that mode, Donkey Kong Bananza's upscaler read its transposed matrices (LDSM.MT88) four times too far along and the picture came out as an 8 x 8 lattice of garbage
        private static Operand ALocalAddress(EmitterContext context, AmpereOp x, int urLo, bool stride = true)
        {
            Operand ra = Register(x.Ra, RegisterType.Gpr);
            Operand addr = x.Ra == RegisterConsts.RegisterZeroIndex ? Const(0) : stride ? AStride(context, x, ra) : ra;

            if (x.Bit(91) && x.Bits(urLo, urLo + 6) != RegisterConsts.UniformZeroIndex)
            {
                addr = context.IAdd(addr, Register(x.Bits(urLo, urLo + 6), RegisterType.Uniform));
            }

            return addr;
        }

        // LDL / LDS Rd, [Ra + UR + offset]: UR at 32, size 73..76, offset 40..64
        public static void ALdLocalShared(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            StorageKind kind = x.Opcode == AmpereOpcodes.Ldl ? StorageKind.LocalMemory : StorageKind.SharedMemory;

            EmitLoad(context, kind, (LsSize2)x.Bits(73, 76), ALocalAddress(context, x, 32), x.Rd, (int)x.SignedField(40, 64));
        }

        // STL / STS [Ra + UR + offset], Rb: UR at 64
        public static void AStLocalShared(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            StorageKind kind = x.Opcode is 0x387 or 0x987 ? StorageKind.LocalMemory : StorageKind.SharedMemory;

            EmitStore(context, kind, (LsSize2)x.Bits(73, 76), ALocalAddress(context, x, 64), x.Rb, (int)x.SignedField(40, 64));
        }

        // ATOMS Rd, [Ra + offset], Rb: an atomic on shared memory, its operation (87..91) and size (73..76) as ATOMG's, its offset in bytes as STS's (Pokemon Pokopia's 51 compute shaders: ADD on
        // counters at the end of their shared memory, MAX; Splatoon Raiders has 6)
        public static void AAtoms(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool one = x.Opcode == 0xf8c;

            // 0xf8c, ATOMS.POPC.INC: an increment by 1 with no source register, the operation field 10 (the hardware sums the warp's lanes on one address; per lane an add of 1). Its one user is
            // Pokemon Pokopia's luminance histogram, hist[bin]++ (2118ab534fac88c6): the field for Rb names a register the shader never wrote on three of its four paths. Other encodings stop here.
            // upstream (MIT) 03d92a9f; S2Arm's own AAtomsPopcInc (2fd572c87, Pokopia compute 82e0a667bfbe74e7, Eden-NS2 lowering it the same way) is replaced by this: same add of 1 per lane,
            // and this one also adds the uniform register (bit 91) to the address and refuses an operation field other than 10
            if (one ? x.Bits(87, 91) != 10 || !x.Bit(91) || x.Rd != RegisterConsts.RegisterZeroIndex : x.Bit(91))
            {
                throw AFail(context, "ATOMS with a uniform register");
            }

            Operand offset = context.ShiftRightU32(context.IAdd(ALocalAddress(context, x, 64), Const((int)x.SignedField(40, 64))), Const(2));
            Operand id = Const(context.ResourceManager.SharedMemoryId);
            AtomSize size = (AtomSize)x.Bits(73, 76);

            if (one)
            {
                if (Is64BitAtomic(size))
                {
                    EmitAtomicOp64(context, StorageKind.SharedMemory, AtomOp.Add, size, id, offset, Const(1), Const(0));
                }
                else
                {
                    EmitAtomicOp(context, StorageKind.SharedMemory, AtomOp.Add, size, id, offset, Const(1));
                }

                return;
            }

            AtomOp op = (AtomOp)x.Bits(87, 91);

            if (Is64BitAtomic(size))
            {
                (Operand resLow, Operand resHigh) = EmitAtomicOp64(context, StorageKind.SharedMemory, op, size, id, offset, AGpr(x.Rb), AGpr(x.Rb + 1));
                ASetPair(context, x.Rd, resLow, resHigh);
                return;
            }

            Operand value = x.Rb >= RegisterConsts.RegisterZeroIndex ? Const(0) : Register(x.Rb, RegisterType.Gpr);
            Operand res = EmitAtomicOp(context, StorageKind.SharedMemory, op, size, id, offset, value);

            ASet(context, x, res);
        }

        // ---- surfaces ----

        // SULD Rd, [Ra] (0xb97 formatted with a channel mask at 72..76, 0xb99 binary with a size at 73..76) and SUST [Ra], Rb (0xb9b, 0xb9d): the handle as
        // a texture's (40..59), the dimension at 61..64 (1D, 1D buffer, 1D array, 2D, 2D array, 3D: Maxwell's SuDim)
        // 0x998 / 0x99a / 0x99c / 0x99e: the same with the handle in a register at 64..71 (see the table), bindless as Maxwell's SULD.B / SUST.B.
        public static void ASurface(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (bool bindless, int handleReg, int opcode) = ASurfaceHandleReg(context, x);
            (int handle, int cbufSlot) = bindless ? (0, TextureOperation.DefaultCbufSlot) : ATexHandle(context, x);
            bool formatted = opcode is 0xb97 or 0xb9b;
            SuDim dim = (SuDim)x.Bits(61, 64);
            SuSize size = formatted ? 0 : (SuSize)x.Bits(73, 76);
            SuRgba mask = formatted ? (SuRgba)x.Bits(72, 76) : 0;

            if (opcode is 0xb97 or 0xb99)
            {
                EmitSuld(context, CacheOpLd.Ca, dim, size, handle, mask, x.Ra, x.Rd, handleReg, formatted, false, bindless, cbufSlot);
            }
            else
            {
                EmitSust(context, CacheOpSt.Wb, dim, size, handle, mask, x.Ra, x.Rb, handleReg, formatted, false, bindless, cbufSlot);
            }
        }

        // A surface instruction's handle-in-register form (its opcode less 0x1ff): (true, the register at 64..71, the opcode it is a form of). A handle field at 40..59 too is refused.
        private static (bool Bindless, int HandleReg, int Opcode) ASurfaceHandleReg(EmitterContext context, AmpereOp x)
        {
            if (x.Opcode is not (0x998 or 0x99a or 0x99c or 0x99e or 0x394 or 0x3a0))
            {
                return (false, 0, x.Opcode);
            }

            if (x.Bits(40, 60) != 0)
            {
                throw AFail(context, "surface handle register and handle field both set");
            }

            return (true, x.Bits(64, 72), x.Opcode + 0x1ff);
        }

        // SURED [Ra], Rb (0x59f): an image reduction through a handle, laid out as SUATOM with no result: the coordinates from Ra, the value in Rb, the handle at 40..59, the dimension
        // at 61..64, the size at 73..76 and the operation at 87..91 (Eglantine's lowering to Maxwell names the fields). Mario Kart World's compute shader adds 1 at (R4, R5) of a 2D
        // image; its word 2 is SUATOM's in Donkey Kong Bananza's encoding less the predicate result.
        // S2Arm（上游参考实现（MIT）9507c221c）：操作取 87..91 的 SUATOM 同序字段（ADD / MIN / MAX / INC / DEC / AND / OR / XOR，耀西与神秘图鉴的计算着色器用了 MAX、OR、MIN），
        // 其余位仍须是那一式（32 位、无钳位位）；大小非 32 位（其 Nanite 着色器的 MAX.U64）或操作号越过 XOR 照旧拒。句柄在游戏自己的 uniform 缓冲（非 c[2]）的带库号下去，同 SULD / SUST（宿主按 uniform 里的句柄绑图像：反射 img_ubo / NVN_RB_IMGU，可做原子）
        public static void ASured(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (bool bindless, int handleReg, _) = ASurfaceHandleReg(context, x);   // 0x3a0: the handle in a register at 64..71 (the word-2 check below leaves those bits out)

            if ((x.Bits(64, 96) & ~(0xf << 23) & ~(bindless ? 0xff : 0)) != 0x0010e000 || x.Bits(59, 61) != 0 || x.Bits(87, 91) > (int)RedOp.Xor)
            {
                throw AFail(context, $"SURED form {x.Bits(64, 96):x8}");
            }

            (int handle, int cbufSlot) = bindless ? (0, TextureOperation.DefaultCbufSlot) : ATexHandle(context, x);

            // S2Arm: no clamp argument (upstream's EmitSured takes one; ours has none, as EmitSuatom above). A handle in another bank goes with its bank, as SULD / SUST's (ASurface)
            EmitSured(context, (SuDim)x.Bits(61, 64), (RedOp)x.Bits(87, 91), SuatomSize.U32, handle, x.Ra, x.Rb, handleReg, false, isBindless: bindless, cbufSlot: cbufSlot);
        }

        // SUATOM Rd, [Ra], Rb (0x593): an atomic on an image through a handle, laid out as SUST's (handle 40..59, dimension 61..64) and as ATOMG's (operation
        // 87..91, size 73..76, Pu 81..83). Donkey Kong Bananza's append compute shaders take a counter with it (SUATOM.ADD.U32 on a 1D image, the old value
        // shuffled to the warp) before their SUST. A handle in another bank goes with its bank (as ASurface; the host binds it from the uniform word, img_ubo); a predicate result is not met in a game: refused.
        public static void ASuatom(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (bool bindless, int handleReg, _) = ASurfaceHandleReg(context, x);   // 0x394: the handle in a register at 64..71
            (int handle, int cbufSlot) = bindless ? (0, TextureOperation.DefaultCbufSlot) : ATexHandle(context, x);

            if (x.Bits(81, 84) != 7)
            {
                throw AFail(context, "SUATOM with a predicate result");
            }

            EmitSuatom(context, (SuDim)x.Bits(61, 64), (SuatomOp)x.Bits(87, 91), (SuatomSize)x.Bits(73, 76), handle, x.Ra, x.Rb, handleReg, x.Rd, false, isBindless: bindless, compareAndSwap: false, cbufSlot: cbufSlot);
        }

        // BAR.SYNC: the workgroup barrier
        public static void ABar(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            if (x.Bits(77, 80) != 0 && x.Bits(77, 80) != 4)
            {
                throw AFail(context, $"BAR mode {x.Bits(77, 80)}");
            }

            context.Barrier();
        }

        // ---- textures ----

        // Texture dimension (61..64) → Maxwell's TexDim
        private static TexDim ATexDim(EmitterContext context, int dim)
        {
            return dim switch
            {
                0 => TexDim._1d,
                4 => TexDim.Array1d,
                1 => TexDim._2d,
                5 => TexDim.Array2d,
                2 => TexDim._3d,
                3 => TexDim.Cube,
                7 => TexDim.ArrayCube,
                _ => throw AFail(context, $"texture dimension {dim}"),
            };
        }

        // The constant buffer word that holds the texture handle (40..59: word offset 0..14, bank 14..19). NVN keeps the handle table in c[2]
        // (0x20 + 8 slot), the texture buffer Ryujinx assumes; NVN2 compute's handles in c[0] are mapped there (AMapC0); a handle in another bank is passed
        // with its bank.
        private static (int Handle, int CbufSlot) ATexHandle(EmitterContext context, AmpereOp x)
        {
            (int bank, int offset) = AMapC0(context, x.Bits(54, 59), x.Bits(40, 54) * 4);

            return (offset >> 2, bank == 2 ? TextureOperation.DefaultCbufSlot : bank);
        }

        // The two source blocks of a texture instruction from Ra and Rb (n0 and n1 registers). With .SCR (60) the whole sequence was spread over the two
        // registers instead (4 → 2 + 2, 3 → 2 + 1, 2 → 1 + 1; NAK try_scalarize_tex).
        private static (List<Operand> A, List<Operand> B) ATexBlocks(EmitterContext context, AmpereOp x, int n0, int n1)
        {
            List<Operand> seq = [];

            void Take(int reg, int n)
            {
                for (int k = 0; k < n; k++)
                {
                    seq.Add(reg + k >= RegisterConsts.RegisterZeroIndex ? Const(0) : context.Copy(Register(reg + k, RegisterType.Gpr)));
                }
            }

            if (x.Bit(60))
            {
                int total = n0 + n1;

                if (total > 4)
                {
                    throw AFail(context, "texture .SCR with more than four sources");
                }

                int k0 = total >= 3 ? 2 : 1;

                Take(x.Ra, System.Math.Min(k0, total));
                Take(x.Rb, total - System.Math.Min(k0, total));
            }
            else
            {
                Take(x.Ra, n0);
                Take(x.Rb, n1);
            }

            return (seq.GetRange(0, n0), seq.GetRange(n0, seq.Count - n0));
        }

        // The results (mask 72..76) of a texture instruction to their registers: in order to Rd, Rd + 1, ...; with a second destination (64..72) the first
        // two to Rd and the others to it. .F16 (79): two results a register, packed as halves (the first two to Rd, the others to the second destination or
        // Rd + 1).
        private static void ATexResults(EmitterContext context, AmpereOp x, Operand[] results, bool f16)
        {
            int d0 = x.Rd;
            int d1 = x.Rc;
            bool split = d1 != RegisterConsts.RegisterZeroIndex;

            void Write(int reg, Operand value)
            {
                if (reg < RegisterConsts.RegisterZeroIndex)
                {
                    context.Copy(Register(reg, RegisterType.Gpr), value);
                }
            }

            if (d0 == RegisterConsts.RegisterZeroIndex)
            {
                return;
            }

            if (f16)
            {
                for (int pair = 0; pair * 2 < results.Length; pair++)
                {
                    Operand lo = results[pair * 2];
                    Operand hi = pair * 2 + 1 < results.Length ? results[pair * 2 + 1] : ConstF(0);
                    Write(pair == 0 ? d0 : split ? d1 : d0 + 1, context.PackHalf2x16(lo, hi));
                }

                return;
            }

            for (int i = 0; i < results.Length; i++)
            {
                Write(!split || i < 2 ? d0 + i : d1 + i - 2, results[i]);
            }
        }

        // TEX, TLD, TLD4, TMML, TXD. Source blocks (NAK nak_nir_lower_tex, SM70): A = array index, coordinates (TXD: coordinates, then the array index
        // with the offsets in its high half); B = LOD / bias, offset, depth reference, sample (TXD: the derivatives, x and y interleaved). The results are
        // read into locals, then written in Ampere's layout.
        public static void ATex(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int opcode = x.Opcode;

            // TEX through a handle in a register, not named by its offset: the compiler's form for a handle it read itself, usually from a table at a computed offset. BindlessElimination takes the
            // handle from there, as for Maxwell's TEX.B. The other fields are 0xb60's. 0xf60, 0xf63 and 0xf6c (TEX, TLD4 and TXD, whose other fields are 0xb60's, 0xb63's and 0xb6c's): a uniform register at
            // 40..46. 0x361, 0x364 and 0x367 (TEX, TLD4 and TLD, bit 59 set): a register, the first of the second source block,
            // before the LOD (a census of Fire Emblem Fortune's Weave's 3,327: of the sources that an LDC just wrote, always that place, with and without .SCR). Rc stays the second destination in both
            Operand boundHandle = null;
            // 0xf69 and 0x36a are TMML the same way (0xb69's other fields; Kirby Air Riders: 4,776 pixel shaders).
            bool handleInB = opcode is 0x361 or 0x364 or 0x367 or 0x36a;
            bool handleInA = opcode == 0x36d;   // TXD: the handle first in the first block (see the table)
            bool bindless = handleInB || handleInA || opcode is 0xf60 or 0xf63 or 0xf66 or 0xf6c or 0xf69;

            if (opcode is 0xf60 or 0xf63 or 0xf66 or 0xf6c or 0xf69)
            {
                int ur = x.Bits(40, 46);

                boundHandle = ur == RegisterConsts.UniformZeroIndex ? Const(0) : context.Copy(Register(ur, RegisterType.Uniform));
            }

            if (bindless)
            {
                opcode = opcode is 0xf63 or 0xf66 or 0xf6c or 0xf69 ? opcode - 0x400 : opcode is 0x364 or 0x367 or 0x36a or 0x36d ? opcode + 0x7ff : 0xb60;
            }

            TexDim dim = ATexDim(context, x.Bits(61, 64));
            SamplerType type = ConvertSamplerType(dim);
            bool isArray = type.HasFlag(SamplerType.Array);
            int coords = type.Dimensions;
            int mask = x.Bits(72, 76);
            bool f16 = x.Bit(79) && opcode != 0xb6c;

            if (x.Bits(81, 84) != RegisterConsts.PredicateTrueIndex && opcode != 0xb69)
            {
                throw AFail(context, "texture residency predicate");
            }

            TextureFlags flags = TextureFlags.None;
            int lod = 0;
            bool offset = false, depth = false, ms = false, ptp = false;
            int n1 = 0;

            switch (opcode)
            {
                case 0xb60: // TEX: lod 87..90 (0 auto, 1 zero, 2 bias, 3 level), AOFFI 76, depth reference 78
                    lod = x.Bits(87, 90);
                    offset = x.Bit(76);
                    depth = x.Bit(78);
                    if (lod > 3)
                    {
                        throw AFail(context, $"TEX lod mode {lod}");
                    }

                    n1 = (lod >= 2 ? 1 : 0) + (offset ? 1 : 0) + (depth ? 1 : 0);
                    break;
                case 0xb66: // TLD: lod 87..90 (1 zero, 3 level), AOFFI 76, multisample 78
                    lod = x.Bits(87, 90);
                    offset = x.Bit(76);
                    ms = x.Bit(78);
                    if (lod is not 1 and not 3)
                    {
                        throw AFail(context, $"TLD lod mode {lod}");
                    }

                    flags |= TextureFlags.IntCoords;
                    n1 = (lod == 3 ? 1 : 0) + (offset ? 1 : 0) + (ms ? 1 : 0);
                    break;
                case 0xb63: // TLD4: offset mode 76..78 (1 AOFFI, 2 per texel), depth reference 78, component 87..89
                    int offMode = x.Bits(76, 78);
                    depth = x.Bit(78);
                    if (offMode == 3)
                    {
                        throw AFail(context, "TLD4 offset mode 3");
                    }

                    offset = offMode != 0;
                    ptp = offMode == 2;
                    flags |= TextureFlags.Gather;
                    n1 = (offMode == 2 ? 2 : offMode) + (depth ? 1 : 0);
                    break;
                case 0xb6c: // TXD: AOFFI 76
                    offset = x.Bit(76);
                    flags |= TextureFlags.Derivatives;
                    break;
            }

            (int handle, int cbufSlot) = bindless ? (0, TextureOperation.DefaultCbufSlot) : ATexHandle(context, x);
            List<Operand> sources = [];
            Operand arrayIndex = null;
            bool is1DTo2D = false;
            Operand inBounds = null;   // wrapped 1D fetch: in the descriptor's range (else every component reads 0, as the hardware's)

            if (bindless)
            {
                flags |= TextureFlags.Bindless;
            }

            if (opcode == 0xb6c)
            {
                int n0 = coords + (isArray || offset ? 1 : 0);
                (List<Operand> a, List<Operand> b) = ATexBlocks(context, x, n0 + (handleInA ? 1 : 0), 2 * coords);

                if (handleInA)
                {
                    boundHandle = a[0];
                    a = a.GetRange(1, a.Count - 1);
                }

                if (bindless)
                {
                    sources.Add(boundHandle);
                }

                sources.AddRange(a.GetRange(0, coords));

                if (Sample1DAs2D && (type & SamplerType.Mask) == SamplerType.Texture1D)
                {
                    sources.Add(ConstF(0));
                    type = SamplerType.Texture2D | (type & SamplerType.Array);
                    is1DTo2D = true;
                }

                if (isArray)
                {
                    arrayIndex = context.BitwiseAnd(a[coords], Const(0xffff));
                }

                if (isArray)
                {
                    sources.Add(arrayIndex);
                }

                sources.AddRange(b);

                if (is1DTo2D)
                {
                    sources.Add(ConstF(0));
                    sources.Add(ConstF(0));
                }

                if (offset)
                {
                    for (int i = 0; i < coords; i++)
                    {
                        sources.Add(context.BitfieldExtractS32(a[coords], Const(16 + i * 4), Const(4)));
                    }

                    if (is1DTo2D)
                    {
                        sources.Add(Const(0));
                    }

                    flags |= TextureFlags.Offset;
                }
            }
            else
            {
                int n0 = coords + (isArray ? 1 : 0);
                (List<Operand> a, List<Operand> b) = ATexBlocks(context, x, n0, n1 + (handleInB ? 1 : 0));
                int ia = 0, ib = 0;

                if (handleInB)
                {
                    boundHandle = b[ib++];
                }

                if (bindless)
                {
                    sources.Add(boundHandle);
                }

                if (isArray)
                {
                    arrayIndex = a[ia++];
                }

                for (int i = 0; i < coords; i++)
                {
                    sources.Add(a[ia++]);
                }

                // upstream (MIT) 03d92a9f: as on Maxwell (InstEmitTexture.cs), the descriptor decides between a 1D texture and a texture buffer, and with no type answer (no game's NVN2
                // shaders have one) a plain fetch reads 2D at (x & 0x3FFF, x >> 14): a 1D texture, one row on the host, reads (x, 0) as before, and the host binds a texture buffer as rows of
                // 16384 texels over the same memory (nvn_mtl.m tbuf_as_2d). Every other 1D form cannot be a texture buffer and reads row 0. Pokemon Pokopia's KTGL light lists read 0 before
                // this, as a dummy. S2Arm: the wrapped read only where the accessor says the host binds such rows (QueryTexelFetch1DWrap, as the Maxwell TLDS path); elsewhere a plain fetch
                // is a texture buffer unless the answer table names a 1D texture (tbuf, below)
                bool tbuf = false;

                if (Sample1DAs2D && (type & SamplerType.Mask) == SamplerType.Texture1D)
                {
                    bool plainFetch = opcode == 0xb66 && !isArray && lod == 1 && !offset && !ms;
                    bool wrap = plainFetch && context.TranslatorContext.GpuAccessor.QueryTexelFetch1DWrap();
                    SamplerType asked = plainFetch ? context.TranslatorContext.GpuAccessor.QuerySamplerType(handle) : SamplerType.None;

                    tbuf = plainFetch && (asked == SamplerType.TextureBuffer || (!wrap && (asked & SamplerType.Mask) != SamplerType.Texture1D));

                    if (!tbuf)
                    {
                        if (wrap)
                        {
                            // S2Arm 11-04 (exact rows): the 2D form's own size gives the layout. The host binds a descriptor of n elements as W x H texels with W * H = n exactly and, when
                            // H > 1, W a power of two (nvn_tbuf_rows_exact: a texture buffer of n elements; a real 1D texture of n texels is n x 1); x maps to (x & (W - 1), x >> log2 W),
                            // or (x, 0) when H = 1, and a fetch at x >= W * H reads 0 in every component: the hardware's out-of-range fetch for either descriptor (TLD on a buffer reads 0
                            // past its element count). The fixed 16384-texel rows before this had W * H >= n, and on a buffer of more than one partial row (Pokopia: 1,016,320 elements in
                            // 63 rows) x from n to the row's end read the memory after the buffer (tests/ampere_isa tbuf_oob). The host marks such slots "fetch1d_exact" (Program.cs)
                            Operand fetchX = sources[^1];
                            SetBindingPair sizeBinding = context.ResourceManager.GetTextureOrImageBinding(
                                Instruction.TextureQuerySize, SamplerType.Texture2D, TextureFormat.Unknown, TextureFlags.None, cbufSlot, handle);
                            Operand rowW = context.TextureQuerySize(SamplerType.Texture2D, TextureFlags.None, sizeBinding, 0, [Const(0)]);
                            Operand rowsH = context.TextureQuerySize(SamplerType.Texture2D, TextureFlags.None, sizeBinding, 1, [Const(0)]);
                            Operand oneRow = context.ICompareEqual(rowsH, Const(1));
                            sources[^1] = context.ConditionalSelect(oneRow, fetchX, context.BitwiseAnd(fetchX, context.ISubtract(rowW, Const(1))));
                            sources.Add(context.ConditionalSelect(oneRow, Const(0), context.ShiftRightU32(fetchX, context.FindLSB(rowW))));
                            inBounds = context.ICompareLessUnsigned(fetchX, context.IMultiply(rowW, rowsH));
                            context.TranslatorContext.GpuAccessor.RecordTexelFetch1D(handle);
                        }
                        else
                        {
                            sources.Add(opcode == 0xb66 ? Const(0) : ConstF(0));
                        }

                        type = SamplerType.Texture2D | (type & SamplerType.Array);
                        is1DTo2D = true;
                    }
                }

                if (isArray)
                {
                    sources.Add(arrayIndex);
                }

                Operand lodValue = null;

                if ((opcode == 0xb60 && lod >= 2) || (opcode == 0xb66 && lod == 3))
                {
                    lodValue = b[ib++];
                }

                Operand off0 = offset ? b[ib++] : null;
                Operand off1 = ptp ? b[ib++] : null;

                if (depth)
                {
                    sources.Add(b[ib++]);
                    type |= SamplerType.Shadow;
                }

                if (opcode == 0xb60 || opcode == 0xb66)
                {
                    if (!ms && (lod == 1 || lod == 3))
                    {
                        sources.Add(lodValue ?? (opcode == 0xb66 ? Const(0) : ConstF(0)));
                        flags |= TextureFlags.LodLevel;
                    }
                }

                if (offset && opcode != 0xb63)
                {
                    for (int i = 0; i < coords; i++)
                    {
                        sources.Add(context.BitfieldExtractS32(off0, Const(i * 4), Const(4)));
                    }

                    if (is1DTo2D)
                    {
                        sources.Add(Const(0));
                    }

                    flags |= TextureFlags.Offset;
                }
                else if (offset)
                {
                    int texels = ptp ? 4 : 1;

                    for (int i = 0; i < coords * texels; i++)
                    {
                        Operand packed = (i >> 2 & 1) == 0 ? off0 : off1;
                        sources.Add(context.BitfieldExtractS32(packed, Const((i & 3) * 8), Const(6)));
                    }

                    flags |= ptp ? TextureFlags.Offsets : TextureFlags.Offset;
                }

                if (opcode == 0xb60 && lod == 2)
                {
                    sources.Add(lodValue);
                    flags |= TextureFlags.LodBias;
                }

                if (ms)
                {
                    sources.Add(b[ib++]);
                    type |= SamplerType.Multisample;
                }

                if (opcode == 0xb63 && !depth)
                {
                    sources.Add(Const(x.Bits(87, 89)));
                }

                // S2Arm: a buffer texture's texelFetch is TLD.LZ on a 1D target, as a real 1D texture's is; the descriptor decides. Without the wrapped read, taken as a buffer unless the
                // answer table names a 1D texture (it used to need the table to say "buffer", and with no table Pokopia's histogram buffer was declared texture1d and read 0): of Pokopia's
                // 369,741 texture instructions 144,577 are TLD.LZ 1D (in 3,435 shaders) and not one is any other 1D form (no TEX / TLD.LL / array 1D), so its 1D accesses are buffers
                if (tbuf)
                {
                    type = SamplerType.TextureBuffer;
                    sources.RemoveAt(sources.Count - 1);
                    flags &= ~TextureFlags.LodLevel;
                }
            }

            int count = BitOperations.PopCount((uint)mask);
            Operand[] results = new Operand[count];

            for (int i = 0; i < count; i++)
            {
                results[i] = Local();
            }

            if (opcode == 0xb69)
            {
                ATmml(context, type, flags, handle, cbufSlot, mask, results, sources.ToArray(), bindless);
            }
            else
            {
                SetBindingPair setAndBinding = bindless ? default : context.ResourceManager.GetTextureOrImageBinding(
                    Instruction.TextureSample,
                    type,
                    TextureFormat.Unknown,
                    flags,
                    cbufSlot,
                    handle);

                context.TextureSample(type, flags, setAndBinding, mask, results, sources.ToArray());
            }

            if (inBounds != null)
            {
                for (int i = 0; i < count; i++)
                {
                    results[i] = context.ConditionalSelect(inBounds, results[i], Const(0));
                }
            }

            ATexResults(context, x, results, f16);
        }

        // TMML: the LOD a sample would use, x and y in 8.8 fixed point (as Maxwell's)
        private static void ATmml(EmitterContext context, SamplerType type, TextureFlags flags, int handle, int cbufSlot, int mask, Operand[] results, Operand[] sources, bool bindless)
        {
            SetBindingPair setAndBinding = bindless ? default : context.ResourceManager.GetTextureOrImageBinding(Instruction.Lod, type, TextureFormat.Unknown, flags, cbufSlot, handle);
            int r = 0;

            for (int comp = 0; comp < 4; comp++)
            {
                if ((mask & (1 << comp)) == 0)
                {
                    continue;
                }

                if (comp >= 2)
                {
                    context.Copy(results[r++], Const(0));
                    continue;
                }

                Operand res = context.Lod(type, flags, setAndBinding, comp ^ 1, sources);
                context.Copy(results[r++], context.FP32ConvertToS32(context.FPMultiply(res, ConstF(256.0f))));
            }
        }

        // TXQ Rd, Ra: query 62..64 (dimensions with Ra the LOD, texture type); results as the other texture instructions
        public static void ATxq(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int query = x.Bits(62, 64);
            int mask = x.Bits(72, 76);
            // 0x370 is to 0xb6f as 0x361 to 0xb60: the handle in a register, Ra, with the LOD after it (Fire Emblem Fortune's Weave's lighting: MOV R1c, R64; MOV R1d, RZ; TXQ R1d, R1c). The shape
            // has no field here and the size query does not depend on it, so 2D, as Maxwell's bindless TXQ
            // 0xf6f: the handle in a uniform register at 40..46 (as 0xf60's), Ra the LOD alone
            bool handleInUr = x.Opcode == 0xf6f;
            bool bindless = x.Opcode == 0x370 || handleInUr;
            (int handle, int cbufSlot) = bindless ? (0, TextureOperation.DefaultCbufSlot) : ATexHandle(context, x);
            SamplerType type = bindless ? SamplerType.Texture2D : context.TranslatorContext.GpuAccessor.QuerySamplerType(handle);
            TextureFlags flags = bindless ? TextureFlags.Bindless : TextureFlags.None;

            int count = BitOperations.PopCount((uint)mask);
            Operand[] results = new Operand[count];

            for (int i = 0; i < count; i++)
            {
                results[i] = Local();
            }

            Operand Src(int reg) => reg >= RegisterConsts.RegisterZeroIndex ? Const(0) : context.Copy(Register(reg, RegisterType.Gpr));

            Operand UrHandle()
            {
                int ur = x.Bits(40, 46);

                return ur == RegisterConsts.UniformZeroIndex ? Const(0) : context.Copy(Register(ur, RegisterType.Uniform));
            }

            Operand[] sources = handleInUr ? [UrHandle(), Src(x.Ra)] : bindless ? [Src(x.Ra), Src(x.Ra + 1)] : [Src(x.Ra)];

            if (query == 0)
            {
                SetBindingPair setAndBinding = bindless ? default : context.ResourceManager.GetTextureOrImageBinding(
                    Instruction.TextureQuerySize, type, TextureFormat.Unknown, TextureFlags.None, cbufSlot, handle);
                int r = 0;

                for (int comp = 0; comp < 4; comp++)
                {
                    if ((mask & (1 << comp)) != 0)
                    {
                        context.Copy(results[r++], context.TextureQuerySize(type, flags, setAndBinding, comp, sources));
                    }
                }
            }
            else if (query == 1)
            {
                SetBindingPair setAndBinding = bindless ? default : context.ResourceManager.GetTextureOrImageBinding(
                    Instruction.TextureQuerySamples, type, TextureFormat.Unknown, TextureFlags.None, cbufSlot, handle);
                int r = 0;

                for (int comp = 0; comp < 4; comp++)
                {
                    if ((mask & (1 << comp)) != 0)
                    {
                        context.Copy(results[r++], comp == 2 ? context.TextureQuerySamples(type, flags, setAndBinding, sources) : Const(0));
                    }
                }
            }
            else
            {
                throw AFail(context, $"TXQ query {query}");
            }

            ATexResults(context, x, results, false);
        }
    }
}
