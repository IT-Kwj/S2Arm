using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using System.Numerics;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static partial class InstEmit
    {
        public static void Atom(EmitterContext context)
        {
            InstAtom op = context.GetOp<InstAtom>();

            int sOffset = (op.Imm20 << 12) >> 12;

            (Operand addrLow, Operand addrHigh) = Get40BitsAddress(context, new Register(op.SrcA, RegisterType.Gpr), op.E, sOffset);

            if (Is64BitAtomic(op.Size))
            {
                (Operand low, Operand high) = GetGprPair(op.SrcB);
                (Operand resLow, Operand resHigh) = EmitAtomicOp64(context, StorageKind.GlobalMemory, op.Op, op.Size, addrLow, addrHigh, low, high);
                SetGprPair(context, op.Dest, resLow, resHigh);
                return;
            }

            Operand value = GetSrcReg(context, op.SrcB);

            Operand res = EmitAtomicOp(context, StorageKind.GlobalMemory, op.Op, op.Size, addrLow, addrHigh, value);

            context.Copy(GetDest(op.Dest), res);
        }

        // ATOM.CAS Rd, [Ra + 偏移], Rb, Rb+1（Maxwell 全局比较交换）：字段按 Mesa NAK sm50.rs OpAtom::encode 的 CmpExch 分支（MIT）——
        //   操作码 0xee00 + 子操作 15（52..56），Rd 0..8、Ra 8..16、数据 Rb 20..28、地址偏移 28..48（有符号 20 位，同 Atom）、48 地址是寄存器对、49 类型 0 = U32 / 1 = U64、
        //   50..52 数据布局 0 = 打包：Rb 是比较值、Rb+1 是新值（NAK 注：真机只支持打包布局）。Rd 得到原值（同 Ampere ATOMG.CAS，PTX atom.global.cas）。
        //   原先只记日志不出代码：安卓直连整支拒编，拒编后高通驱动编计算管线崩（libllvm-qgl，D-REPA / D-TH5T）；iOS 出库读成旧值。
        //   只收 32 位打包形式；64 位、非打包照旧拒，日志点名
        public static void AtomCas(EmitterContext context)
        {
            InstAtomCas op = context.GetOp<InstAtomCas>();
            ulong raw = context.CurrOp.RawOpCode;
            int type = (int)((raw >> 49) & 1);

            if (type != 0 || op.BcRz != 0)
            {
                context.TranslatorContext.GpuAccessor.Log($"Shader instruction AtomCas is not implemented (type {type}, layout {op.BcRz}).");
                return;
            }

            int sOffset = ((int)((raw >> 28) & 0xFFFFF) << 12) >> 12;

            (Operand addrLow, Operand addrHigh) = Get40BitsAddress(context, new Register(op.SrcA, RegisterType.Gpr), op.E, sOffset);

            Operand expected = GetSrcReg(context, op.SrcB);
            Operand value = op.SrcB == RegisterConsts.RegisterZeroIndex ? Const(0) : Register(op.SrcB + 1, RegisterType.Gpr);

            Operand res = context.AtomicCompareAndSwap(StorageKind.GlobalMemory, addrLow, addrHigh, expected, value);

            context.Copy(GetDest(op.Dest), res);
        }

        public static void Atoms(EmitterContext context)
        {
            if (context.TranslatorContext.Definitions.Stage != ShaderStage.Compute)
            {
                context.TranslatorContext.GpuAccessor.Log($"Atoms instruction is not valid on \"{context.TranslatorContext.Definitions.Stage}\" stage.");
                return;
            }

            InstAtoms op = context.GetOp<InstAtoms>();

            Operand offset = context.ShiftRightU32(GetSrcReg(context, op.SrcA), Const(2));

            int sOffset = (op.Imm22 << 10) >> 10;

            offset = context.IAdd(offset, Const(sOffset));

            AtomSize size = op.AtomsSize switch
            {
                AtomsSize.S32 => AtomSize.S32,
                AtomsSize.U64 => AtomSize.U64,
                AtomsSize.S64 => AtomSize.S64,
                _ => AtomSize.U32,
            };

            Operand id = Const(context.ResourceManager.SharedMemoryId);

            if (Is64BitAtomic(size))
            {
                (Operand low, Operand high) = GetGprPair(op.SrcB);
                (Operand resLow, Operand resHigh) = EmitAtomicOp64(context, StorageKind.SharedMemory, op.AtomOp, size, id, offset, low, high);
                SetGprPair(context, op.Dest, resLow, resHigh);
                return;
            }

            Operand value = GetSrcReg(context, op.SrcB);
            Operand res = EmitAtomicOp(context, StorageKind.SharedMemory, op.AtomOp, size, id, offset, value);

            context.Copy(GetDest(op.Dest), res);
        }

        public static void Ldc(EmitterContext context)
        {
            InstLdc op = context.GetOp<InstLdc>();

            if (op.LsSize > LsSize2.B64)
            {
                context.TranslatorContext.GpuAccessor.Log($"Invalid LDC size: {op.LsSize}.");
                return;
            }

            bool isSmallInt = op.LsSize < LsSize2.B32;

            int count = op.LsSize == LsSize2.B64 ? 2 : 1;

            Operand slot = Const(op.CbufSlot);
            Operand srcA = GetSrcReg(context, op.SrcA);

            if (op.AddressMode is AddressMode.Is or AddressMode.Isl)
            {
                slot = context.IAdd(slot, context.BitfieldExtractU32(srcA, Const(16), Const(16)));
                srcA = context.BitwiseAnd(srcA, Const(0xffff));
            }

            Operand addr = context.IAdd(srcA, Const(Imm16ToSInt(op.CbufOffset)));
            Operand wordOffset = context.ShiftRightU32(addr, Const(2));

            for (int index = 0; index < count; index++)
            {
                Register dest = new(op.Dest + index, RegisterType.Gpr);

                if (dest.IsRZ)
                {
                    break;
                }

                Operand offset = context.IAdd(wordOffset, Const(index));
                Operand value = EmitLoadConstant(context, slot, offset);

                if (isSmallInt)
                {
                    value = ExtractSmallInt(context, (LsSize)op.LsSize, GetBitOffset(context, addr), value);
                }

                context.Copy(Register(dest), value);
            }
        }

        public static void Ldg(EmitterContext context)
        {
            InstLdg op = context.GetOp<InstLdg>();

            EmitLdg(context, op.LsSize, op.SrcA, op.Dest, Imm24ToSInt(op.Imm24), op.E);
        }

        public static void Ldl(EmitterContext context)
        {
            InstLdl op = context.GetOp<InstLdl>();

            EmitLoad(context, StorageKind.LocalMemory, op.LsSize, GetSrcReg(context, op.SrcA), op.Dest, Imm24ToSInt(op.Imm24));
        }

        public static void Lds(EmitterContext context)
        {
            if (context.TranslatorContext.Definitions.Stage != ShaderStage.Compute)
            {
                context.TranslatorContext.GpuAccessor.Log($"Lds instruction is not valid on \"{context.TranslatorContext.Definitions.Stage}\" stage.");
                return;
            }

            InstLds op = context.GetOp<InstLds>();

            EmitLoad(context, StorageKind.SharedMemory, op.LsSize, GetSrcReg(context, op.SrcA), op.Dest, Imm24ToSInt(op.Imm24));
        }

        public static void Red(EmitterContext context)
        {
            InstRed op = context.GetOp<InstRed>();

            (Operand addrLow, Operand addrHigh) = Get40BitsAddress(context, new Register(op.SrcA, RegisterType.Gpr), op.E, op.Imm20);

            if (Is64BitAtomic(op.RedSize))
            {
                (Operand low, Operand high) = GetGprPair(op.SrcB);
                EmitAtomicOp64(context, StorageKind.GlobalMemory, (AtomOp)op.RedOp, op.RedSize, addrLow, addrHigh, low, high);
                return;
            }

            EmitAtomicOp(context, StorageKind.GlobalMemory, (AtomOp)op.RedOp, op.RedSize, addrLow, addrHigh, GetDest(op.SrcB));
        }

        public static void Stg(EmitterContext context)
        {
            InstStg op = context.GetOp<InstStg>();

            EmitStg(context, op.LsSize, op.SrcA, op.Dest, Imm24ToSInt(op.Imm24), op.E);
        }

        public static void Stl(EmitterContext context)
        {
            InstStl op = context.GetOp<InstStl>();

            EmitStore(context, StorageKind.LocalMemory, op.LsSize, GetSrcReg(context, op.SrcA), op.Dest, Imm24ToSInt(op.Imm24));
        }

        public static void Sts(EmitterContext context)
        {
            if (context.TranslatorContext.Definitions.Stage != ShaderStage.Compute)
            {
                context.TranslatorContext.GpuAccessor.Log($"Sts instruction is not valid on \"{context.TranslatorContext.Definitions.Stage}\" stage.");
                return;
            }

            InstSts op = context.GetOp<InstSts>();

            EmitStore(context, StorageKind.SharedMemory, op.LsSize, GetSrcReg(context, op.SrcA), op.Dest, Imm24ToSInt(op.Imm24));
        }

        // banks: the banks a run-time slot can be, when the caller knows them (Ampere's LDC .IS, ARuntimeBanks); else the accessor's bound banks
        private static Operand EmitLoadConstant(EmitterContext context, Operand slot, Operand offset, uint? banks = null)
        {
            Operand vecIndex = context.ShiftRightU32(offset, Const(2));
            Operand elemIndex = context.BitwiseAnd(offset, Const(3));

            if (slot.Type == OperandType.Constant)
            {
                int binding = context.ResourceManager.GetConstantBufferBinding(slot.Value);
                return context.Load(StorageKind.ConstantBuffer, binding, Const(0), vecIndex, elemIndex);
            }
            else
            {
                Operand value = Const(0);

                uint cbUseMask = banks ?? context.TranslatorContext.GpuAccessor.QueryConstantBufferUse();

                while (cbUseMask != 0)
                {
                    int cbIndex = BitOperations.TrailingZeroCount(cbUseMask);
                    int binding = context.ResourceManager.GetConstantBufferBinding(cbIndex);

                    Operand isCurrent = context.ICompareEqual(slot, Const(cbIndex));
                    Operand currentValue = context.Load(StorageKind.ConstantBuffer, binding, Const(0), vecIndex, elemIndex);

                    value = context.ConditionalSelect(isCurrent, currentValue, value);

                    cbUseMask &= ~(1u << cbIndex);
                }

                return value;
            }
        }

        private static bool Is64BitAtomic(AtomSize type)
        {
            return type is AtomSize.U64 or AtomSize.S64;
        }

        private static (Operand Low, Operand High) GetGprPair(int reg)
        {
            Operand low = reg >= RegisterConsts.RegisterZeroIndex ? Const(0) : Register(reg, RegisterType.Gpr);
            int highIndex = reg | 1;
            Operand high = highIndex >= RegisterConsts.RegisterZeroIndex ? Const(0) : Register(highIndex, RegisterType.Gpr);

            return (low, high);
        }

        private static void SetGprPair(EmitterContext context, int rd, Operand low, Operand high)
        {
            if (rd < RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(rd, RegisterType.Gpr), low);
            }

            int highIndex = rd | 1;

            if (highIndex < RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(highIndex, RegisterType.Gpr), high);
            }
        }

        // 32 位 IR 的 64 位原子拆成两个 32 位原子：全局内存的第二字是地址 + 4（带进位），共享内存是字下标 + 1。
        private static (Operand Low, Operand High) GetSecondWordAddress(
            EmitterContext context,
            StorageKind storageKind,
            Operand e0,
            Operand e1)
        {
            if (storageKind == StorageKind.GlobalMemory)
            {
                Operand low = context.IAdd(e0, Const(4));
                Operand carry = context.ConditionalSelect(context.ICompareLessUnsigned(low, e0), Const(1), Const(0));
                Operand high = context.IAdd(e1, carry);

                return (low, high);
            }

            return (e0, context.IAdd(e1, Const(1)));
        }

        // S2Arm（#2750）：Maxwell RED / ATOM / ATOMS 与 Ampere RED / ATOMG / ATOMS 的 64 位归约。
        //   32 位 IR 没有 64 位原子：Add 的低字加完把进位加到高字，并发加的进位之和等于 64 位和的进位，最终 64 位结果准确；
        //   And / Or / Xor 两字独立，最终结果同样准确。ATOM 返回的本线程旧值在无并发时准确，并发时高低字不保证来自同一时刻。
        //   Min / Max / Exch 不能拆成两个 32 位原子还保持 64 位语义，保留原有日志。
        private static (Operand Low, Operand High) EmitAtomicOp64(
            EmitterContext context,
            StorageKind storageKind,
            AtomOp op,
            AtomSize type,
            Operand e0,
            Operand e1,
            Operand valueLow,
            Operand valueHigh)
        {
            switch (op)
            {
                case AtomOp.Add:
                    {
                        Operand oldLow = context.AtomicAdd(storageKind, e0, e1, valueLow);
                        Operand newLow = context.IAdd(oldLow, valueLow);
                        Operand carry = context.ConditionalSelect(context.ICompareLessUnsigned(newLow, oldLow), Const(1), Const(0));
                        (Operand highLow, Operand highHigh) = GetSecondWordAddress(context, storageKind, e0, e1);
                        Operand oldHigh = context.AtomicAdd(storageKind, highLow, highHigh, context.IAdd(valueHigh, carry));

                        return (oldLow, oldHigh);
                    }
                case AtomOp.And:
                    {
                        Operand oldLow = context.AtomicAnd(storageKind, e0, e1, valueLow);
                        (Operand highLow, Operand highHigh) = GetSecondWordAddress(context, storageKind, e0, e1);
                        Operand oldHigh = context.AtomicAnd(storageKind, highLow, highHigh, valueHigh);

                        return (oldLow, oldHigh);
                    }
                case AtomOp.Or:
                    {
                        Operand oldLow = context.AtomicOr(storageKind, e0, e1, valueLow);
                        (Operand highLow, Operand highHigh) = GetSecondWordAddress(context, storageKind, e0, e1);
                        Operand oldHigh = context.AtomicOr(storageKind, highLow, highHigh, valueHigh);

                        return (oldLow, oldHigh);
                    }
                case AtomOp.Xor:
                    {
                        Operand oldLow = context.AtomicXor(storageKind, e0, e1, valueLow);
                        (Operand highLow, Operand highHigh) = GetSecondWordAddress(context, storageKind, e0, e1);
                        Operand oldHigh = context.AtomicXor(storageKind, highLow, highHigh, valueHigh);

                        return (oldLow, oldHigh);
                    }
                case AtomOp.Min:
                case AtomOp.Max:
                case AtomOp.Exch:
                    context.TranslatorContext.GpuAccessor.Log($"Invalid reduction type: {type}.");
                    break;
                default:
                    context.TranslatorContext.GpuAccessor.Log($"Invalid atomic operation: {op}.");
                    break;
            }

            return (Const(0), Const(0));
        }

        private static Operand EmitAtomicOp(
            EmitterContext context,
            StorageKind storageKind,
            AtomOp op,
            AtomSize type,
            Operand e0,
            Operand e1,
            Operand value)
        {
            Operand res = Const(0);

            switch (op)
            {
                case AtomOp.Add:
                    if (type is AtomSize.S32 or AtomSize.U32)
                    {
                        res = context.AtomicAdd(storageKind, e0, e1, value);
                    }
                    else if (type == AtomSize.F32FtzRn && context.TranslatorContext.Definitions.Stage == ShaderStage.Compute &&
                             context.TranslatorContext.GpuAccessor.QueryHostSupportsFloatAtomicAdd())
                    {
                        // S2Arm 12-02: the consumer adds floats into a word natively (Metal, spirv_msl.cpp spvS2AFAddBits): no compare-and-swap loop. In one action
                        // game's frame ~768 threadgroups contended for the same four words through the loop below (1.38 ms for one 96-group kernel on an M1 Pro);
                        // the native add took the frame's compute section from 3.45 to 2.27 ms. Compute shaders only (fragment atomics need SPIRV-Cross's discard handling)
                        res = context.AtomicAddF32(storageKind, e0, e1, value);
                    }
                    else if (type == AtomSize.F32FtzRn)
                    {
                        // S2Arm 11-05: a 32-bit float add (RED.E.ADD.F32.FTZ.RN / ATOM .F32; Zelda: Ocarina of Time, 398 in 33 shaders, which the old log-and-drop path lost:
                        // luminance and histogram sums). No float atomic in the IR: a compare-and-swap loop on the word's bits, which returns the value before this thread's add,
                        // as the atomic does. Bits are compared, so a NaN in memory does not loop forever. 11-06 (upstream (MIT) b1d7c707): every storage kind, not only global
                        // memory: ATOMS.ADD.F32 on shared memory took the same log-and-drop path
                        Operand lblRetry = Label();
                        context.MarkLabel(lblRetry);
                        Operand old = context.Load(storageKind, e0, e1);
                        Operand sum = context.FPAdd(old, value);
                        Operand seen = context.AtomicCompareAndSwap(storageKind, e0, e1, old, sum);
                        context.BranchIfFalse(lblRetry, context.ICompareEqual(seen, old));
                        res = old;
                    }
                    else if (type == AtomSize.F16x2FtzRn)
                    {
                        // S2Arm 11-17: a packed pair of half-float adds (RED / ATOM .F16x2.FTZ.RN; a full scan of 25 packaged libraries, 501,335 shaders, found 2 in one game,
                        // which the log-and-drop path lost). The same compare-and-swap loop as the 32-bit float add above: each half of the word is added in 32 bits and packed
                        // back, rounding to nearest (an fp32 sum of two halves rounded to half is the correctly rounded half sum: 24 bits >= 2 x 11 + 2); half denormals are kept, not
                        // flushed as FTZ would. Returns the word before this thread's add
                        Operand lblRetry = Label();
                        context.MarkLabel(lblRetry);
                        Operand old = context.Load(storageKind, e0, e1);
                        Operand lo = context.FPAdd(context.UnpackHalf2x16Low(old), context.UnpackHalf2x16Low(value));
                        Operand hi = context.FPAdd(context.UnpackHalf2x16High(old), context.UnpackHalf2x16High(value));
                        Operand sum = context.PackHalf2x16(lo, hi);
                        Operand seen = context.AtomicCompareAndSwap(storageKind, e0, e1, old, sum);
                        context.BranchIfFalse(lblRetry, context.ICompareEqual(seen, old));
                        res = old;
                    }
                    else
                    {
                        context.TranslatorContext.GpuAccessor.Log($"Invalid reduction type: {type}.");
                    }

                    break;
                case AtomOp.Min:
                    if (type == AtomSize.S32)
                    {
                        res = context.AtomicMinS32(storageKind, e0, e1, value);
                    }
                    else if (type == AtomSize.U32)
                    {
                        res = context.AtomicMinU32(storageKind, e0, e1, value);
                    }
                    else
                    {
                        context.TranslatorContext.GpuAccessor.Log($"Invalid reduction type: {type}.");
                    }

                    break;
                case AtomOp.Max:
                    if (type == AtomSize.S32)
                    {
                        res = context.AtomicMaxS32(storageKind, e0, e1, value);
                    }
                    else if (type == AtomSize.U32)
                    {
                        res = context.AtomicMaxU32(storageKind, e0, e1, value);
                    }
                    else
                    {
                        context.TranslatorContext.GpuAccessor.Log($"Invalid reduction type: {type}.");
                    }

                    break;
                case AtomOp.And:
                    if (type is AtomSize.S32 or AtomSize.U32)
                    {
                        res = context.AtomicAnd(storageKind, e0, e1, value);
                    }
                    else
                    {
                        context.TranslatorContext.GpuAccessor.Log($"Invalid reduction type: {type}.");
                    }

                    break;
                case AtomOp.Or:
                    if (type is AtomSize.S32 or AtomSize.U32)
                    {
                        res = context.AtomicOr(storageKind, e0, e1, value);
                    }
                    else
                    {
                        context.TranslatorContext.GpuAccessor.Log($"Invalid reduction type: {type}.");
                    }

                    break;
                case AtomOp.Xor:
                    if (type is AtomSize.S32 or AtomSize.U32)
                    {
                        res = context.AtomicXor(storageKind, e0, e1, value);
                    }
                    else
                    {
                        context.TranslatorContext.GpuAccessor.Log($"Invalid reduction type: {type}.");
                    }

                    break;
                case AtomOp.Exch:
                    if (type is AtomSize.S32 or AtomSize.U32)
                    {
                        res = context.AtomicSwap(storageKind, e0, e1, value);
                    }
                    else
                    {
                        context.TranslatorContext.GpuAccessor.Log($"Invalid reduction type: {type}.");
                    }

                    break;
                default:
                    context.TranslatorContext.GpuAccessor.Log($"Invalid atomic operation: {op}.");
                    break;
            }

            return res;
        }

        private static void EmitLoad(
            EmitterContext context,
            StorageKind storageKind,
            LsSize2 size,
            Operand srcA,
            int rd,
            int offset)
        {
            if (size > LsSize2.B128)
            {
                context.TranslatorContext.GpuAccessor.Log($"Invalid load size: {size}.");
                return;
            }

            int id = storageKind == StorageKind.LocalMemory
                ? context.ResourceManager.LocalMemoryId
                : context.ResourceManager.SharedMemoryId;
            bool isSmallInt = size < LsSize2.B32;

            int count = size switch
            {
                LsSize2.B64 => 2,
                LsSize2.B128 => 4,
                _ => 1,
            };

            Operand baseOffset = context.Copy(srcA);

            for (int index = 0; index < count; index++)
            {
                Register dest = new(rd + index, RegisterType.Gpr);

                if (dest.IsRZ)
                {
                    break;
                }

                Operand byteOffset = context.IAdd(baseOffset, Const(offset + index * 4));
                Operand wordOffset = context.ShiftRightU32(byteOffset, Const(2)); // Word offset = byte offset / 4 (one word = 4 bytes).
                Operand bitOffset = GetBitOffset(context, byteOffset);
                Operand value = context.Load(storageKind, id, wordOffset);

                if (isSmallInt)
                {
                    value = ExtractSmallInt(context, (LsSize)size, bitOffset, value);
                }

                context.Copy(Register(dest), value);
            }
        }

        private static void EmitLdg(
            EmitterContext context,
            LsSize size,
            int ra,
            int rd,
            int offset,
            bool extended)
        {
            int count = GetVectorCount(size);
            StorageKind storageKind = GetStorageKind(size);

            (_, Operand addrHigh) = Get40BitsAddress(context, new Register(ra, RegisterType.Gpr), extended, offset);

            Operand srcA = context.Copy(new Operand(new Register(ra, RegisterType.Gpr)));

            for (int index = 0; index < count; index++)
            {
                Register dest = new(rd + index, RegisterType.Gpr);

                if (dest.IsRZ)
                {
                    break;
                }

                Operand value = context.Load(storageKind, context.IAdd(srcA, Const(offset + index * 4)), addrHigh);

                context.Copy(Register(dest), value);
            }
        }

        private static void EmitStore(
            EmitterContext context,
            StorageKind storageKind,
            LsSize2 size,
            Operand srcA,
            int rd,
            int offset)
        {
            if (size > LsSize2.B128)
            {
                context.TranslatorContext.GpuAccessor.Log($"Invalid store size: {size}.");
                return;
            }

            int id = storageKind == StorageKind.LocalMemory
                ? context.ResourceManager.LocalMemoryId
                : context.ResourceManager.SharedMemoryId;
            bool isSmallInt = size < LsSize2.B32;

            int count = size switch
            {
                LsSize2.B64 => 2,
                LsSize2.B128 => 4,
                _ => 1,
            };

            Operand baseOffset = context.Copy(srcA);

            for (int index = 0; index < count; index++)
            {
                bool isRz = rd + index >= RegisterConsts.RegisterZeroIndex;

                Operand value = Register(isRz ? rd : rd + index, RegisterType.Gpr);
                Operand byteOffset = context.IAdd(baseOffset, Const(offset + index * 4));
                Operand wordOffset = context.ShiftRightU32(byteOffset, Const(2));
                Operand bitOffset = GetBitOffset(context, byteOffset);

                if (isSmallInt && storageKind == StorageKind.LocalMemory)
                {
                    Operand word = context.Load(storageKind, id, wordOffset);

                    value = InsertSmallInt(context, (LsSize)size, bitOffset, word, value);
                }

                if (storageKind == StorageKind.LocalMemory)
                {
                    context.Store(storageKind, id, wordOffset, value);
                }
                else if (storageKind == StorageKind.SharedMemory)
                {
                    switch (size)
                    {
                        case LsSize2.U8:
                        case LsSize2.S8:
                            context.Store(StorageKind.SharedMemory8, id, byteOffset, value);
                            break;
                        case LsSize2.U16:
                        case LsSize2.S16:
                            context.Store(StorageKind.SharedMemory16, id, byteOffset, value);
                            break;
                        default:
                            context.Store(storageKind, id, wordOffset, value);
                            break;
                    }
                }
            }
        }

        private static void EmitStg(
            EmitterContext context,
            LsSize2 size,
            int ra,
            int rd,
            int offset,
            bool extended)
        {
            if (size > LsSize2.B128)
            {
                context.TranslatorContext.GpuAccessor.Log($"Invalid store size: {size}.");
                return;
            }

            int count = GetVectorCount((LsSize)size);
            StorageKind storageKind = GetStorageKind((LsSize)size);

            (_, Operand addrHigh) = Get40BitsAddress(context, new Register(ra, RegisterType.Gpr), extended, offset);

            Operand srcA = context.Copy(new Operand(new Register(ra, RegisterType.Gpr)));

            for (int index = 0; index < count; index++)
            {
                bool isRz = rd + index >= RegisterConsts.RegisterZeroIndex;

                Operand value = Register(isRz ? rd : rd + index, RegisterType.Gpr);

                Operand addrLowOffset = context.IAdd(srcA, Const(offset + index * 4));

                context.Store(storageKind, addrLowOffset, addrHigh, value);
            }
        }

        private static StorageKind GetStorageKind(LsSize size)
        {
            return size switch
            {
                LsSize.U8 => StorageKind.GlobalMemoryU8,
                LsSize.S8 => StorageKind.GlobalMemoryS8,
                LsSize.U16 => StorageKind.GlobalMemoryU16,
                LsSize.S16 => StorageKind.GlobalMemoryS16,
                _ => StorageKind.GlobalMemory,
            };
        }

        private static int GetVectorCount(LsSize size)
        {
            return size switch
            {
                LsSize.B64 => 2,
                LsSize.B128 or LsSize.UB128 => 4,
                _ => 1,
            };
        }

        private static (Operand, Operand) Get40BitsAddress(
            EmitterContext context,
            Register ra,
            bool extended,
            int offset)
        {
            Operand addrLow = Register(ra);
            Operand addrHigh;

            if (extended && !ra.IsRZ)
            {
                addrHigh = Register(ra.Index + 1, RegisterType.Gpr);
            }
            else
            {
                addrHigh = Const(0);
            }

            Operand baseLow = addrLow;

            addrLow = context.IAdd(addrLow, Const(offset));

            if (extended)
            {
                // 偏移是有符号 20 / 24 位：正偏移看进位、负偏移看借位（同 Ampere AGlobalAddress）。原先负偏移也按无符号比进位，
                // [R4:R5 - 8] 这类地址高字多出 1、落到 4 GiB 之外（ATOM.CAS 单测「负偏移」一例先红后绿）
                Operand carry = offset >= 0
                    ? context.ConditionalSelect(context.ICompareLessUnsigned(addrLow, baseLow), Const(1), Const(0))
                    : context.ConditionalSelect(context.ICompareGreaterUnsigned(addrLow, baseLow), Const(-1), Const(0));

                addrHigh = context.IAdd(addrHigh, carry);
            }

            return (addrLow, addrHigh);
        }

        private static Operand GetBitOffset(EmitterContext context, Operand baseOffset)
        {
            // Note: bit offset = (baseOffset & 0b11) * 8.
            // Addresses should be always aligned to the integer type,
            // so we don't need to take unaligned addresses into account.
            return context.ShiftLeft(context.BitwiseAnd(baseOffset, Const(3)), Const(3));
        }

        private static Operand ExtractSmallInt(
            EmitterContext context,
            LsSize size,
            Operand bitOffset,
            Operand value)
        {
            value = context.ShiftRightU32(value, bitOffset);

            switch (size)
            {
                case LsSize.U8:
                    value = ZeroExtendTo32(context, value, 8);
                    break;
                case LsSize.U16:
                    value = ZeroExtendTo32(context, value, 16);
                    break;
                case LsSize.S8:
                    value = SignExtendTo32(context, value, 8);
                    break;
                case LsSize.S16:
                    value = SignExtendTo32(context, value, 16);
                    break;
            }

            return value;
        }

        private static Operand InsertSmallInt(
            EmitterContext context,
            LsSize size,
            Operand bitOffset,
            Operand word,
            Operand value)
        {
            switch (size)
            {
                case LsSize.U8:
                case LsSize.S8:
                    value = context.BitwiseAnd(value, Const(0xff));
                    value = context.BitfieldInsert(word, value, bitOffset, Const(8));
                    break;

                case LsSize.U16:
                case LsSize.S16:
                    value = context.BitwiseAnd(value, Const(0xffff));
                    value = context.BitfieldInsert(word, value, bitOffset, Const(16));
                    break;
            }

            return value;
        }
    }
}
