using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using System.Collections.Generic;

using static Ryujinx.Graphics.Shader.StructuredIr.AstHelper;

namespace Ryujinx.Graphics.Shader.StructuredIr
{
    // S2A：拉平后的同值比较链改成 switch。
    // 客体按一个值分几十路（一款大型 3D 游戏的 Pbr 片元：同一个常量缓冲值跟 92 个常数比，45 条链）。TailChainFlattening 拉平后每节仍是一个分支，
    // 而每节都把要传下去的值换个变量名重写一遍（v_i = F ? e : v_{i-1}），N 节就是 N 个合流点、每个合流点每个变量一个 phi：前端 IR 26744 个 phi，
    // Apple 后端编满 600 秒被杀。把整条链改成无条件选值也不行：74 路的常量缓冲读全部同时活着，后端峰值 9.5 GB 以上。
    // 改成 switch 后每路只在命中时读、链尾一个合流点：同一片元 247 秒编完、峰值 3.2 GB。
    //
    // 只认拉平链里的「带键节」（j 是 TailChainFlattening 的链标志，节 = if (j) { … }）：
    //   S 形（谓词转选值 / 条件块）：拷贝 …  F = (X == K)  拷贝 / d = F ? e : s / if (F) { … } …  j = !F
    //   E 形（if / else 链拉平后）：  拷贝 …  j = !(X == K)  if (!j) { A }
    // 拷贝 = d = s（s 是局部变量或常量）。节没命中（F 假）时只剩拷贝与 s 一支，所以前面若干节没命中的效果可以按拷贝链合成成「入链时的值」；
    // 命中的那一节照原样执行（F 按真）。连续 ≥ MinCases 个不同的 K、同一个 X（纯表达式，不读链里写的变量）就改：
    //   if (j) { switch (X) { case K_m: 需要的变量 = 前 m 节合成的值; 第 m 节命中时的语句; j = false;   default: 需要的变量 = 全部节合成的值 } }
    // 「需要的变量」= 链里拷贝写过、且链外会读或这一路会读的变量；其余变量不赋值，原来链里写了但链外不读的值本来就不可见，
    // 原来链里没写的保持入链值：逐位等价（单测：tests/tail_chain_select 两份程序在每个键、键间值、链外值上的写入轨迹逐条相同）。
    // 同一个 K 出现两次时后一节命中不了，只留它没命中时的拷贝。分支体里不许 break / continue（switch 里会改成跳出 switch）。
    static class SwitchFormation
    {
        /// <summary>一段连续带键节里不同的 K 至少这么多才改 switch。</summary>
        public const int MinCases = 8;

        private sealed class Section
        {
            public AstBlock Block;
            public IAstNode X;
            public int Key;
            public AstOperand F;                                // S 形的键变量；E 形为 null
            public bool KeepsFlag;                              // 链尾一节（S 形）没有 j = !F：命中后原链不改 j
            public readonly List<(AstOperand Dest, AstOperand Src)> Miss = [];   // 没命中时依次执行的拷贝
            public readonly List<IAstNode> Hit = [];            // 命中时依次执行的语句（已按 F 为真改写，j = false 另加）
            public readonly List<IAstNode> Discard = [];        // 改完要从树上摘掉引用的节点
        }

        /// <summary>树上现有的节点（判「链外有没有读」只算还在树上的读：AstOptimizer.RemoveEmptyBlocks 删空 if 时不撤条件里的使用登记，
        /// 查表链末节「@P BRA 尾」跳到下一条留下的空 if (!F) {} 被删后，F 仍登记着一个已不在树上的 !F）。</summary>
        public static HashSet<IAstNode> LiveNodes(AstBlock main)
        {
            HashSet<IAstNode> live = [];
            Collect(main, live, []);
            return live;
        }

        /// <param name="live">LiveNodes 的结果；本遍新建的节点改写时补进去</param>
        public static void Form(StructuredProgramContext context, List<AstBlock> sections, HashSet<IAstNode> live)
        {
            if (sections.Count < MinCases || sections[0].Condition is not AstOperand { Type: OperandType.LocalVariable } j)
            {
                return;
            }

            int start = 0;

            while (start < sections.Count)
            {
                List<Section> run = [];
                IAstNode x = null;

                for (int index = start; index < sections.Count; index++)
                {
                    Section section = Parse(sections[index], j, index == sections.Count - 1, live);

                    if (section == null || (x != null && !SameExpr(x, section.X)))
                    {
                        break;
                    }

                    x ??= section.X;
                    run.Add(section);
                }

                if (run.Count == 0)
                {
                    start++;
                    continue;
                }

                TryEmit(context, j, run, live);
                start += run.Count;
            }
        }

        // ---- 认节 ----

        private static Section Parse(AstBlock block, AstOperand j, bool last, HashSet<IAstNode> live)
        {
            if (block.Parent == null || block.Type != AstBlockType.If || block.Condition != j || HasElse(block))
            {
                return null;
            }

            Section section = new() { Block = block };
            bool keyed = false, ended = false;

            foreach (IAstNode node in block)
            {
                if (ended)
                {
                    return null;
                }

                switch (node)
                {
                    case AstComment:
                        section.Discard.Add(node);
                        break;

                    case AstAssignment asg when !keyed && asg.Destination is AstOperand { Type: OperandType.LocalVariable } f && f != j &&
                                                f.VarType == AggregateType.Bool && Compare(asg.Source, out IAstNode x, out int key, out bool negated) && !negated:
                        // S 形：F = (X == K)
                        section.F = f;
                        section.X = x;
                        section.Key = key;
                        section.Discard.Add(asg);
                        keyed = true;
                        break;

                    case AstAssignment asg when !keyed && asg.Destination == j && Compare(asg.Source, out IAstNode x, out int key, out bool negated) && negated:
                        // E 形：j = !(X == K)，后面只能跟 if (!j) { A }
                        section.X = x;
                        section.Key = key;
                        section.Discard.Add(asg);
                        keyed = true;
                        break;

                    case AstAssignment asg when keyed && section.F != null && asg.Destination == j:
                        // S 形收尾：j = !F
                        if (asg.Source is not AstOperation { Inst: Instruction.LogicalNot } endNot || endNot.GetSource(0) != section.F)
                        {
                            return null;
                        }

                        section.Discard.Add(asg);
                        ended = true;
                        break;

                    case AstAssignment asg when asg.Destination is AstOperand { Type: OperandType.LocalVariable } d && d != j && d != section.F &&
                                                asg.Source is AstOperand s && IsCopySource(s, j, section.F):
                        // 拷贝：没命中、命中都执行
                        section.Miss.Add((d, s));
                        section.Hit.Add(asg);
                        break;

                    case AstAssignment asg when keyed && section.F != null && asg.Destination is AstOperand { Type: OperandType.LocalVariable } d && d != j && d != section.F &&
                                                asg.Source is AstOperation sel && (sel.Inst & Instruction.Mask) == Instruction.ConditionalSelect &&
                                                sel.GetSource(0) == section.F && sel.GetSource(2) is AstOperand s && IsCopySource(s, j, section.F) &&
                                                IsPureExpr(sel.GetSource(1)) && !Reads(sel.GetSource(1), section.F) && !Reads(sel.GetSource(1), j):
                        // d = F ? e : s：没命中是拷贝 d = s，命中是 d = e
                        section.Miss.Add((d, s));
                        section.Hit.Add(asg);
                        break;

                    case AstBlock guard when keyed && section.F != null && guard.Type == AstBlockType.If && guard.Condition == section.F && !HasElse(guard) &&
                                             IsSwitchArm(guard, j, section.F):
                        // if (F) { … }：没命中不执行，命中照原样
                        section.Hit.Add(guard);
                        break;

                    case AstBlock arm when keyed && section.F == null && arm.Type == AstBlockType.If && !HasElse(arm) &&
                                           arm.Condition is AstOperation { Inst: Instruction.LogicalNot } armNot && armNot.GetSource(0) == j &&
                                           IsSwitchArm(arm, j, null):
                        // E 形：if (!j) { A }
                        section.Hit.Add(arm);
                        ended = true;
                        break;

                    default:
                        return null;
                }
            }

            // 链尾一节后面没有下一节，拉平时就不写 j = !F
            if (!ended && last && keyed && section.F != null)
            {
                ended = true;
                section.KeepsFlag = true;
            }

            if (!ended || !IsPureExpr(section.X))
            {
                return null;
            }

            // 键变量只在本节里用（链外读它就不能删）
            if (section.F != null && !OnlyUsedIn(section.F, block, live))
            {
                return null;
            }

            return section;
        }

        // X == K / K == X（E 形外面再包一层取反，或直接写成 X != K）
        private static bool Compare(IAstNode node, out IAstNode x, out int key, out bool negated)
        {
            x = null;
            key = 0;
            negated = false;

            if (node is AstOperation { Inst: Instruction.LogicalNot } outer)
            {
                negated = true;
                node = outer.GetSource(0);
            }

            if (node is not AstOperation cmp || cmp.SourcesCount != 2)
            {
                return false;
            }

            if (cmp.Inst == Instruction.CompareNotEqual)
            {
                if (negated)
                {
                    return false;
                }

                negated = true;
            }
            else if (cmp.Inst != Instruction.CompareEqual)
            {
                return false;
            }

            if (cmp.GetSource(1) is AstOperand { Type: OperandType.Constant } c1)
            {
                x = cmp.GetSource(0);
                key = c1.Value;
            }
            else if (cmp.GetSource(0) is AstOperand { Type: OperandType.Constant } c0)
            {
                x = cmp.GetSource(1);
                key = c0.Value;
            }
            else
            {
                return false;
            }

            return x is not AstOperand { Type: OperandType.Constant };
        }

        private static bool IsCopySource(AstOperand s, AstOperand j, AstOperand f)
        {
            return s != j && s != f && (s.Type == OperandType.Constant || s.Type == OperandType.LocalVariable);
        }

        // 分支体：命中时原样执行，只要求里面没有 break / continue、不读写链标志与键变量
        private static bool IsSwitchArm(AstBlock block, AstOperand j, AstOperand f)
        {
            foreach (IAstNode node in block)
            {
                switch (node)
                {
                    case AstOperation { Inst: Instruction.LoopBreak or Instruction.LoopContinue }:
                        return false;
                    case AstBlock inner:
                        if ((inner.Condition != null && (Reads(inner.Condition, j) || (f != null && Reads(inner.Condition, f)))) || !IsSwitchArm(inner, j, f))
                        {
                            return false;
                        }

                        break;
                    case AstAssignment asg:
                        if (asg.Destination == j || (f != null && asg.Destination == f) || Reads(asg.Source, j) || (f != null && Reads(asg.Source, f)))
                        {
                            return false;
                        }

                        break;
                    case AstOperation op:
                        if (Reads(op, j) || (f != null && Reads(op, f)))
                        {
                            return false;
                        }

                        break;
                }
            }

            return true;
        }

        // ---- 改写 ----

        private static void TryEmit(StructuredProgramContext context, AstOperand j, List<Section> run, HashSet<IAstNode> live)
        {
            HashSet<int> keys = [];
            List<Section> armed = [];

            foreach (Section section in run)
            {
                if (keys.Add(section.Key))
                {
                    armed.Add(section);
                }
            }

            if (armed.Count < MinCases)
            {
                return;
            }

            // 链里所有节点（判「链外会读」用）与链里写过的变量
            HashSet<IAstNode> inside = [];
            HashSet<AstOperand> written = [];

            foreach (Section section in run)
            {
                Collect(section.Block, inside, written);
            }

            // X 不能读链里写的变量（只在链头求一次值）
            if (ReadsAny(run[0].X, written))
            {
                return;
            }

            HashSet<AstOperand> missDests = [];

            foreach (Section section in run)
            {
                foreach ((AstOperand dest, _) in section.Miss)
                {
                    missDests.Add(dest);
                }
            }

            List<AstOperand> liveOut = [];

            foreach (AstOperand dest in Ordered(run))
            {
                if (missDests.Contains(dest) && UsedOutside(dest, inside, live))
                {
                    liveOut.Add(dest);
                }
            }

            // 先把每一路要赋的值算好，有一路出现「读到同一路先赋过的变量」就整段不改
            Dictionary<AstOperand, AstOperand> composed = [];
            List<(int Key, List<(AstOperand, AstOperand)> Pre, Section Section)> cases = [];

            foreach (Section section in run)
            {
                if (armed.Contains(section))
                {
                    List<AstOperand> needed = [.. liveOut];

                    foreach (IAstNode node in section.Hit)
                    {
                        foreach (AstOperand read in ReadsOf(node))
                        {
                            if (missDests.Contains(read) && !needed.Contains(read))
                            {
                                needed.Add(read);
                            }
                        }
                    }

                    List<(AstOperand, AstOperand)> pre = Pre(needed, composed);

                    if (pre == null)
                    {
                        return;
                    }

                    cases.Add((section.Key, pre, section));
                }

                foreach ((AstOperand dest, AstOperand src) in section.Miss)
                {
                    composed[dest] = Resolve(src, composed);
                }
            }

            List<(AstOperand, AstOperand)> fallback = Pre(liveOut, composed);

            if (fallback == null)
            {
                return;
            }

            // 落树
            AstBlock first = run[0].Block;
            AstBlock parent = first.Parent;
            AstBlock guard = new(AstBlockType.If, j);
            parent.AddBefore(first, guard);

            IAstNode x = run[0].X;
            AstBlock sw = new(AstBlockType.Switch, x);
            guard.Add(sw);

            foreach ((int key, List<(AstOperand, AstOperand)> pre, Section section) in cases)
            {
                AstBlock arm = new(AstBlockType.Case) { CaseValue = key };
                sw.Add(arm);

                foreach ((AstOperand dest, AstOperand src) in pre)
                {
                    arm.Add(Assign(dest, Copy(src)));
                }

                foreach (IAstNode node in section.Hit)
                {
                    section.Block.Remove(node);
                    Hit(arm, node, section.F, j);
                }

                if (!section.KeepsFlag)
                {
                    arm.Add(Assign(j, Const(IrConsts.False)));
                }
            }

            AstBlock other = new(AstBlockType.Default);
            sw.Add(other);

            foreach ((AstOperand dest, AstOperand src) in fallback)
            {
                other.Add(Assign(dest, Copy(src)));
            }

            // 原来的节整块摘掉：选择值 X 挪进 switch，其余引用全部解开
            foreach (Section section in run)
            {
                parent.Remove(section.Block);
                Unhook(section.Block, x);
            }

            Collect(guard, live, []);   // 新建的块与赋值算在树上（之后别的链判链外读时要看得见）
        }

        // 命中语句落进分支：d = F ? e : s 改成 d = e；if (F) { B } / if (!j) { A } 拆开放进分支；拷贝原样
        private static void Hit(AstBlock arm, IAstNode node, AstOperand f, AstOperand j)
        {
            if (node is AstAssignment asg && asg.Source is AstOperation sel && f != null && (sel.Inst & Instruction.Mask) == Instruction.ConditionalSelect && sel.GetSource(0) == f)
            {
                IAstNode value = sel.GetSource(1);
                RemoveUse(sel.GetSource(0), sel);
                RemoveUse(sel.GetSource(1), sel);
                RemoveUse(sel.GetSource(2), sel);
                RemoveDef(asg.Destination, asg);
                RemoveUse(asg.Source, asg);
                arm.Add(Assign(asg.Destination, value));
            }
            else if (node is AstBlock block && block.Type == AstBlockType.If)
            {
                IAstNode cond = block.Condition;
                block.Condition = null;

                if (cond is AstOperation condOp)
                {
                    RemoveUse(condOp.GetSource(0), condOp);
                }

                while (block.First is IAstNode inner)
                {
                    block.Remove(inner);
                    arm.Add(inner);
                }
            }
            else
            {
                arm.Add(node);
            }
        }

        // 每一路要赋的值：needed 里被前面的节拷贝改过的变量赋入链值；某个来源本身又在这一路被先赋值就放弃（不排序，保守）
        private static List<(AstOperand, AstOperand)> Pre(List<AstOperand> needed, Dictionary<AstOperand, AstOperand> composed)
        {
            List<(AstOperand, AstOperand)> pre = [];
            HashSet<AstOperand> assigned = [];

            foreach (AstOperand v in needed)
            {
                if (composed.TryGetValue(v, out AstOperand src) && src != v)
                {
                    pre.Add((v, src));
                    assigned.Add(v);
                }
            }

            foreach ((_, AstOperand src) in pre)
            {
                if (assigned.Contains(src))
                {
                    return null;
                }
            }

            return pre;
        }

        private static AstOperand Resolve(AstOperand src, Dictionary<AstOperand, AstOperand> composed)
        {
            return src.Type == OperandType.LocalVariable && composed.TryGetValue(src, out AstOperand value) ? value : src;
        }

        private static IAstNode Copy(AstOperand src)
        {
            return src.Type == OperandType.Constant ? Const(src.Value) : src;
        }

        // ---- 工具 ----

        private static bool HasElse(AstBlock block)
        {
            return Next(block) is AstBlock next && (next.Type == AstBlockType.Else || next.Type == AstBlockType.ElseIf);
        }

        private static IEnumerable<AstOperand> Ordered(List<Section> run)
        {
            HashSet<AstOperand> seen = [];

            foreach (Section section in run)
            {
                foreach ((AstOperand dest, _) in section.Miss)
                {
                    if (seen.Add(dest))
                    {
                        yield return dest;
                    }
                }
            }
        }

        private static void Collect(IAstNode node, HashSet<IAstNode> inside, HashSet<AstOperand> written)
        {
            inside.Add(node);

            switch (node)
            {
                case AstBlock block:
                    if (block.Condition != null)
                    {
                        Collect(block.Condition, inside, written);
                    }

                    foreach (IAstNode child in block)
                    {
                        Collect(child, inside, written);
                    }

                    break;
                case AstAssignment asg:
                    if (asg.Destination is AstOperand { Type: OperandType.LocalVariable } d)
                    {
                        written.Add(d);
                    }

                    Collect(asg.Source, inside, written);
                    break;
                case AstOperation op:
                    for (int index = 0; index < op.SourcesCount; index++)
                    {
                        Collect(op.GetSource(index), inside, written);
                    }

                    break;
            }
        }

        private static bool UsedOutside(AstOperand v, HashSet<IAstNode> inside, HashSet<IAstNode> live)
        {
            foreach (IAstNode use in v.Uses)
            {
                if (!inside.Contains(use) && live.Contains(use))
                {
                    return true;
                }
            }

            return false;
        }

        private static bool OnlyUsedIn(AstOperand v, AstBlock block, HashSet<IAstNode> live)
        {
            HashSet<IAstNode> inside = [];
            Collect(block, inside, []);
            return !UsedOutside(v, inside, live);
        }

        private static IEnumerable<AstOperand> ReadsOf(IAstNode node)
        {
            List<AstOperand> reads = [];

            void Walk(IAstNode n)
            {
                switch (n)
                {
                    case AstOperand { Type: OperandType.LocalVariable } v:
                        reads.Add(v);
                        break;
                    case AstOperation op:
                        for (int index = 0; index < op.SourcesCount; index++)
                        {
                            Walk(op.GetSource(index));
                        }

                        break;
                    case AstAssignment asg:
                        Walk(asg.Source);
                        break;
                    case AstBlock block:
                        if (block.Condition != null)
                        {
                            Walk(block.Condition);
                        }

                        foreach (IAstNode child in block)
                        {
                            Walk(child);
                        }

                        break;
                }
            }

            Walk(node);
            return reads;
        }

        private static bool Reads(IAstNode node, AstOperand v)
        {
            foreach (AstOperand read in ReadsOf(node))
            {
                if (read == v)
                {
                    return true;
                }
            }

            return false;
        }

        private static bool ReadsAny(IAstNode node, HashSet<AstOperand> vars)
        {
            foreach (AstOperand read in ReadsOf(node))
            {
                if (vars.Contains(read))
                {
                    return true;
                }
            }

            return false;
        }

        private static bool SameExpr(IAstNode a, IAstNode b)
        {
            if (a == b)
            {
                return true;
            }

            switch (a)
            {
                case AstOperand oa when b is AstOperand ob:
                    return oa.Type == ob.Type && oa.Type == OperandType.Constant && oa.Value == ob.Value;
                case AstOperation pa when b is AstOperation pb && a is not AstTextureOperation && b is not AstTextureOperation:
                    if (pa.Inst != pb.Inst || pa.StorageKind != pb.StorageKind || pa.Index != pb.Index || pa.SourcesCount != pb.SourcesCount)
                    {
                        return false;
                    }

                    for (int index = 0; index < pa.SourcesCount; index++)
                    {
                        if (!SameExpr(pa.GetSource(index), pb.GetSource(index)))
                        {
                            return false;
                        }
                    }

                    return true;
                default:
                    return false;
            }
        }

        // 摘掉 node 子树里的定义 / 使用登记；keep（挪进 switch 的选择值）原样留着
        private static void Unhook(IAstNode node, IAstNode keep)
        {
            switch (node)
            {
                case AstBlock block:
                    if (block.Condition != null)
                    {
                        IAstNode cond = block.Condition;
                        RemoveUse(cond, block);
                        Unhook(cond, keep);
                    }

                    foreach (IAstNode child in block)
                    {
                        Unhook(child, keep);
                    }

                    break;
                case AstAssignment asg:
                    RemoveDef(asg.Destination, asg);
                    RemoveUse(asg.Source, asg);
                    Unhook(asg.Source, keep);
                    break;
                case AstOperation op when op != keep:
                    for (int index = 0; index < op.SourcesCount; index++)
                    {
                        IAstNode source = op.GetSource(index);
                        RemoveUse(source, op);

                        if (source != keep)
                        {
                            Unhook(source, keep);
                        }
                    }

                    break;
            }
        }

        // 纯表达式：只有算术 / 逻辑 / 比较 / 转换 / 选择，读只允许常量下标的常量缓冲与输入
        private static bool IsPureExpr(IAstNode node)
        {
            switch (node)
            {
                case AstOperand operand:
                    return operand.Type is OperandType.Constant or OperandType.LocalVariable;
                case AstTextureOperation:
                    return false;
                case AstOperation operation:
                    if (!IsPureInst(operation))
                    {
                        return false;
                    }

                    for (int index = 0; index < operation.SourcesCount; index++)
                    {
                        if (!IsPureExpr(operation.GetSource(index)))
                        {
                            return false;
                        }
                    }

                    return true;
                default:
                    return false;
            }
        }

        private static bool IsPureInst(AstOperation operation)
        {
            switch (operation.Inst & Instruction.Mask)
            {
                case Instruction.Load:
                    if (operation.StorageKind != StorageKind.ConstantBuffer && operation.StorageKind != StorageKind.Input)
                    {
                        return false;
                    }

                    for (int index = 0; index < operation.SourcesCount; index++)
                    {
                        if (operation.GetSource(index) is not AstOperand { Type: OperandType.Constant })
                        {
                            return false;
                        }
                    }

                    return true;
                case Instruction.Absolute:
                case Instruction.Add:
                case Instruction.BitCount:
                case Instruction.BitfieldExtractS32:
                case Instruction.BitfieldExtractU32:
                case Instruction.BitfieldInsert:
                case Instruction.BitfieldReverse:
                case Instruction.BitwiseAnd:
                case Instruction.BitwiseExclusiveOr:
                case Instruction.BitwiseNot:
                case Instruction.BitwiseOr:
                case Instruction.Ceiling:
                case Instruction.Clamp:
                case Instruction.ClampU32:
                case Instruction.CompareEqual:
                case Instruction.CompareGreater:
                case Instruction.CompareGreaterOrEqual:
                case Instruction.CompareGreaterOrEqualU32:
                case Instruction.CompareGreaterU32:
                case Instruction.CompareLess:
                case Instruction.CompareLessOrEqual:
                case Instruction.CompareLessOrEqualU32:
                case Instruction.CompareLessU32:
                case Instruction.CompareNotEqual:
                case Instruction.ConditionalSelect:
                case Instruction.ConvertFP32ToFP64:
                case Instruction.ConvertFP64ToFP32:
                case Instruction.ConvertFP32ToS32:
                case Instruction.ConvertFP32ToU32:
                case Instruction.ConvertFP64ToS32:
                case Instruction.ConvertFP64ToU32:
                case Instruction.ConvertS32ToFP32:
                case Instruction.ConvertS32ToFP64:
                case Instruction.ConvertU32ToFP32:
                case Instruction.ConvertU32ToFP64:
                case Instruction.Copy:
                case Instruction.Divide:
                case Instruction.FindLSB:
                case Instruction.FindMSBS32:
                case Instruction.FindMSBU32:
                case Instruction.Floor:
                case Instruction.FusedMultiplyAdd:
                case Instruction.IsNan:
                case Instruction.LogicalAnd:
                case Instruction.LogicalExclusiveOr:
                case Instruction.LogicalNot:
                case Instruction.LogicalOr:
                case Instruction.Maximum:
                case Instruction.MaximumU32:
                case Instruction.Minimum:
                case Instruction.MinimumU32:
                case Instruction.Multiply:
                case Instruction.MultiplyHighS32:
                case Instruction.MultiplyHighU32:
                case Instruction.Negate:
                case Instruction.Round:
                case Instruction.ShiftLeft:
                case Instruction.ShiftRightS32:
                case Instruction.ShiftRightU32:
                case Instruction.Subtract:
                case Instruction.Truncate:
                    return true;
                default:
                    return false;
            }
        }
    }
}
