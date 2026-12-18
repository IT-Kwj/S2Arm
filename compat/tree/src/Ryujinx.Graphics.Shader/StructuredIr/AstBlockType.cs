namespace Ryujinx.Graphics.Shader.StructuredIr
{
    enum AstBlockType
    {
        DoWhile,
        If,
        Else,
        ElseIf,
        Main,
        While,
        Switch,    // S2A：Condition 是选择值（整数），子块只有 Case / Default（SwitchFormation.cs）
        Case,      // S2A：CaseValue 是这一路的常量；出口隐含 break，体内不许 break / continue
        Default,   // S2A：没有一路命中时走这里
    }
}
