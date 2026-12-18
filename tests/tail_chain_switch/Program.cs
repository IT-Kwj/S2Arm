// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
using Ryujinx.Graphics.Shader;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.StructuredIr;
using Ryujinx.Graphics.Shader.Translation;
using System.Text;

// TailChainFlattening + SwitchFormation (compat/tree/.../StructuredIr/) on real AST nodes.
// Each case builds the same selection chain twice; one copy goes through TailChainFlattening.Flatten (which hands the flattened
//   chains to SwitchFormation). The small interpreter below (independent of the passes; three-valued: a local never assigned reads
//   as undefined) runs both programs on every key, on values between keys and outside the chain; the store traces must be identical.
// Positive cases also require exactly one switch with one case per distinct key; negative cases require no switch (and still equal traces).
static class Program
{
    private static int _passed;
    private static int _failed;

    private static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static void Run(string name, Action test)
    {
        try { test(); _passed++; Console.WriteLine($"PASS {name}"); }
        catch (Exception error) { _failed++; Console.Error.WriteLine($"FAIL {name}: {error.Message}"); }
    }

    private static AstOperand C(int value) => new(OperandType.Constant, value);
    private static AstOperation Op(Instruction inst, params IAstNode[] args) => new(inst, args);
    private static AstOperation Cb(int index) => new(Instruction.Load, StorageKind.ConstantBuffer, false, [C(0), C(0), C(index)], 3);
    private static AstOperation Store(int field, IAstNode value) => new(Instruction.Store, StorageKind.StorageBuffer, false, [C(0), C(0), C(field), value], 4);

    private enum Shape { Select, Guarded, ElseChain }

    private sealed record Spec
    {
        public Shape Shape { get; init; } = Shape.Select;
        public int N { get; init; } = 12;
        public int[] Keys { get; init; }                  // null：100 + 10 i
        public int OtherSelectorAt { get; init; } = -1;   // 从这一节起改比另一个值（cb[5]）
        public bool SelectorWrittenInChain { get; init; } // 选择值是链里写的局部变量
        public bool KeyReadAfter { get; init; }           // 链后读某一节的键变量
        public bool DeadUseOfLastKey { get; init; }       // 末节键变量另有一个不在树上的 !F（同 AstOptimizer 删空 if 留下的使用登记）
    }

    private sealed class Built
    {
        public StructuredProgramContext Context;
        public AstBlock Main => Context.CurrentFunction.MainBlock;
    }

    private static int Key(Spec spec, int i) => spec.Keys?[i] ?? 100 + 10 * i;

    // 选择值 X = cb[0]（或 cb[5]）。三种形状都把命中那一路的 cb 值写进 a、b，链后把 a、b、c（及 hit）写进存储。
    private static Built Build(Spec spec)
    {
        StructuredProgramContext context = new(null, new ShaderDefinitions(ShaderStage.Fragment, 1, 1, 1), null, false);
        context.EnterFunction(1, "test", AggregateType.Void, [], []);
        AstBlock main = context.CurrentFunction.MainBlock;
        AstOperand Local(AggregateType type = AggregateType.S32) => context.NewTemp(type);

        AstOperand sel = null;
        IAstNode X(int i)
        {
            if (spec.SelectorWrittenInChain) return sel;
            return spec.OtherSelectorAt >= 0 && i >= spec.OtherSelectorAt ? Cb(5) : Cb(0);
        }

        AstOperand outA = Local(), outB = Local(), c = Local();
        AstOperand firstKey = null;
        main.Add(new AstAssignment(outA, C(-1)));
        main.Add(new AstAssignment(c, C(7)));
        if (spec.SelectorWrittenInChain)
        {
            sel = Local();
            main.Add(new AstAssignment(sel, Cb(0)));
        }

        if (spec.Shape == Shape.ElseChain)
        {
            AstBlock container = main;
            for (int i = 0; i < spec.N; i++)
            {
                AstBlock arm = new(AstBlockType.If, Op(Instruction.CompareEqual, X(i), C(Key(spec, i))));
                container.Add(arm);
                arm.Add(new AstAssignment(outA, Cb(10 + i)));
                arm.Add(Store(8, Op(Instruction.Add, outA, C(i))));                // 分支体里有存储：只能命中时执行
                if (spec.SelectorWrittenInChain && i == 2) arm.Add(new AstAssignment(sel, C(Key(spec, 5))));
                AstBlock other = new(AstBlockType.Else);
                container.Add(other);
                container = other;
            }
            container.Add(new AstAssignment(outB, Cb(60)));                         // 都没命中
        }
        else
        {
            // if (cb[3] != 0) { 节 0; if (!F0) { 节 1; if (!F1) { … } } }
            AstOperand prevA = C(1), prevB = Local();                               // prevB 入链前没赋值
            AstBlock container = new(AstBlockType.If, Op(Instruction.CompareNotEqual, Cb(3), C(0)));
            main.Add(container);
            for (int i = 0; i < spec.N; i++)
            {
                AstOperand f = Local(AggregateType.Bool);
                firstKey ??= f;
                container.Add(new AstAssignment(f, Op(Instruction.CompareEqual, X(i), C(Key(spec, i)))));
                AstOperand va = Local(), vb = Local();
                if (spec.Shape == Shape.Select)
                {
                    container.Add(new AstAssignment(va, Op(Instruction.ConditionalSelect, f, Cb(10 + i), prevA)));
                    container.Add(new AstAssignment(vb, Op(Instruction.ConditionalSelect, f, Op(Instruction.Add, Cb(30 + i), c), prevB)));
                }
                else
                {
                    AstOperand ta = Local(), tb = Local();
                    container.Add(new AstAssignment(ta, prevA));
                    container.Add(new AstAssignment(tb, prevB));
                    AstBlock guarded = new(AstBlockType.If, f);
                    container.Add(guarded);
                    guarded.Add(new AstAssignment(ta, Cb(10 + i)));
                    guarded.Add(new AstAssignment(tb, Op(Instruction.Add, Cb(30 + i), c)));
                    container.Add(new AstAssignment(va, ta));
                    container.Add(new AstAssignment(vb, tb));
                }
                container.Add(new AstAssignment(outA, va));
                container.Add(new AstAssignment(outB, vb));
                if (spec.SelectorWrittenInChain && i == 2) container.Add(new AstAssignment(sel, C(Key(spec, 5))));
                if (spec.DeadUseOfLastKey && i == spec.N - 1) _ = Op(Instruction.LogicalNot, f);
                prevA = va;
                prevB = vb;
                if (i < spec.N - 1)
                {
                    AstBlock next = new(AstBlockType.If, Op(Instruction.LogicalNot, f));
                    container.Add(next);
                    container = next;
                }
            }
        }

        main.Add(Store(0, outA));
        main.Add(Store(1, outB));
        main.Add(Store(2, c));
        if (spec.KeyReadAfter) main.Add(Store(3, firstKey));
        return new Built { Context = context };
    }

    // ---- interpreter (independent of the passes); null = undefined ----
    private sealed class Machine(int[] cb)
    {
        private readonly Dictionary<AstOperand, int?> _locals = [];
        public readonly List<string> Trace = [];

        public void Execute(AstBlock main) => Block(main);

        private void Block(AstBlock block)
        {
            bool taken = false;
            foreach (IAstNode node in block)
            {
                switch (node)
                {
                    case AstBlock { Type: AstBlockType.If } b:
                        int? c = Eval(b.Condition);
                        Check(c != null, "branch on an undefined value");
                        taken = c != 0;
                        if (taken) Block(b);
                        break;
                    case AstBlock { Type: AstBlockType.Else } e:
                        if (!taken) Block(e);
                        break;
                    case AstBlock { Type: AstBlockType.Switch } s:
                        int? v = Eval(s.Condition);
                        Check(v != null, "switch on an undefined value");
                        AstBlock arm = s.OfType<AstBlock>().FirstOrDefault(a => a.Type == AstBlockType.Case && a.CaseValue == v)
                            ?? s.OfType<AstBlock>().FirstOrDefault(a => a.Type == AstBlockType.Default);
                        Check(s.OfType<AstBlock>().Count(a => a.Type == AstBlockType.Case && a.CaseValue == v) <= 1, $"duplicate case {v}");
                        if (arm != null) Block(arm);
                        break;
                    case AstBlock other:
                        throw new Exception($"interpreter: unsupported block {other.Type}");
                    default:
                        Statement(node);
                        break;
                }
            }
        }

        private void Statement(IAstNode node)
        {
            switch (node)
            {
                case AstComment:
                    return;
                case AstAssignment asg:
                    _locals[(AstOperand)asg.Destination] = Eval(asg.Source);
                    return;
                case AstOperation { Inst: Instruction.Store } o:
                    int? v = Eval(o.GetSource(3));
                    Trace.Add($"store [{((AstOperand)o.GetSource(2)).Value}] = {(v == null ? "undef" : v.ToString())}");
                    return;
                default:
                    throw new Exception($"interpreter: unsupported statement {node.GetType().Name}");
            }
        }

        private int? Eval(IAstNode node)
        {
            switch (node)
            {
                case AstOperand { Type: OperandType.Constant } c:
                    return c.Value;
                case AstOperand { Type: OperandType.LocalVariable } l:
                    return _locals.TryGetValue(l, out int? value) ? value : null;
                case AstOperation o:
                    int? A(int i) => Eval(o.GetSource(i));
                    int? Both(Func<int, int, int> fn) { int? p = A(0), q = A(1); return p == null || q == null ? null : fn(p.Value, q.Value); }
                    switch (o.Inst & Instruction.Mask)
                    {
                        case Instruction.Load:
                            Check(o.StorageKind == StorageKind.ConstantBuffer, "only constant-buffer reads here");
                            return cb[((AstOperand)o.GetSource(2)).Value];
                        case Instruction.Add: return Both((p, q) => unchecked(p + q));
                        case Instruction.CompareEqual: return Both((p, q) => p == q ? 1 : 0);
                        case Instruction.CompareNotEqual: return Both((p, q) => p != q ? 1 : 0);
                        case Instruction.LogicalNot: { int? p = A(0); return p == null ? null : p == 0 ? 1 : 0; }
                        case Instruction.ConditionalSelect: { int? s = A(0); Check(s != null, "select on an undefined value"); return s != 0 ? A(1) : A(2); }
                        default: throw new Exception($"interpreter: unsupported op {o.Inst}");
                    }
                default:
                    throw new Exception($"interpreter: unsupported operand {node}");
            }
        }
    }

    private static int Count(AstBlock block, AstBlockType type)
    {
        int n = 0;
        foreach (IAstNode node in block)
        {
            if (node is AstBlock child)
            {
                if (child.Type == type) n++;
                n += Count(child, type);
            }
        }
        return n;
    }

    // cb[0] = cb[5] = x；cb[3] 控制链头（0 时整条链跳过）；其余每格一个不同的值
    private static int[] Buffer(int x, int head)
    {
        int[] cb = new int[128];
        for (int i = 0; i < cb.Length; i++) cb[i] = 3 * i + 1;
        cb[0] = x;
        cb[5] = x;
        cb[3] = head;
        return cb;
    }

    private static IEnumerable<int> Probe(Spec spec) =>
        Enumerable.Range(0, spec.N).SelectMany(i => new[] { Key(spec, i), Key(spec, i) + 3 }).Concat([0, 99, 1000, -5]);

    // 两份程序在每个探测值、链头开 / 关下的写入轨迹逐条相同；返回改后的 switch 块数与 case 块数
    private static (int Switches, int Cases) Equivalent(Spec spec)
    {
        Built original = Build(spec);
        Built changed = Build(spec);
        TailChainFlattening.Flatten(changed.Context);
        foreach (int head in new[] { 1, 0 })
        {
            foreach (int key in Probe(spec))
            {
                Machine p = new(Buffer(key, head)), q = new(Buffer(key, head));
                p.Execute(original.Main);
                q.Execute(changed.Main);
                Check(p.Trace.SequenceEqual(q.Trace), $"x = {key}, head {head}: original {string.Join(" | ", p.Trace)}; changed {string.Join(" | ", q.Trace)}");
            }
        }
        return (Count(changed.Main, AstBlockType.Switch), Count(changed.Main, AstBlockType.Case));
    }

    private static void Positive(Spec spec, int cases)
    {
        (int switches, int found) = Equivalent(spec);
        Check(switches == 1 && found == cases, $"expected 1 switch with {cases} cases, got {switches} / {found}");
    }

    private static void Negative(Spec spec)
    {
        (int switches, _) = Equivalent(spec);
        Check(switches == 0, $"must not form a switch, got {switches}");
    }

    public static int Main()
    {
        Run("positive: select chain (predicated values turned into selects)", () => Positive(new Spec(), 12));
        Run("positive: guarded-block chain (older translation)", () => Positive(new Spec { Shape = Shape.Guarded }, 12));
        Run("positive: if / else chain with stores in the arms", () => Positive(new Spec { Shape = Shape.ElseChain }, 12));
        Run("positive: minimum case count", () => Positive(new Spec { N = SwitchFormation.MinCases }, SwitchFormation.MinCases));
        Run("positive: last key also has a use no longer in the tree", () => Positive(new Spec { DeadUseOfLastKey = true }, 12));
        Run("positive: repeated key keeps only its first arm", () =>
            Positive(new Spec { N = 10, Keys = [100, 110, 120, 130, 110, 140, 150, 160, 170, 180] }, 9));

        Console.WriteLine("【负对照开始】");
        Run("negative: selector changes half way (two runs below MinCases)", () => Negative(new Spec { OtherSelectorAt = 6 }));
        Run("negative: selector is a local written inside the chain", () => Negative(new Spec { SelectorWrittenInChain = true }));
        Run("negative: else chain whose selector is written in an arm", () => Negative(new Spec { Shape = Shape.ElseChain, SelectorWrittenInChain = true }));
        Run("negative: fewer distinct keys than MinCases", () =>
            Negative(new Spec { N = 10, Keys = [100, 110, 120, 130, 100, 110, 120, 130, 140, 150] }));
        Run("negative: key flag read after the chain", () => Negative(new Spec { N = SwitchFormation.MinCases, KeyReadAfter = true }));
        Console.WriteLine("【负对照结束】");

        Console.WriteLine($"tail chain switch: {_passed} passed, {_failed} failed");
        return _failed == 0 ? 0 : 1;
    }
}
