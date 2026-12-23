namespace Ryujinx.Graphics.Shader.IntermediateRepresentation
{
    class Function
    {
        public BasicBlock[] Blocks { get; }

        public string Name { get; }

        public bool ReturnsValue { get; }

        public int InArgumentsCount { get; }
        public int OutArgumentsCount { get; }

        public int? HmmaVectorScratch { get; init; }

        // S2A（#2918）：S2ANarrowWarp 按 32 道模拟时 warp 跨两个子组，HMMA 块的读写要用工作组屏障同步（缺省子组屏障）
        public bool S2AWorkgroupBarrier { get; set; }

        public Function(BasicBlock[] blocks, string name, bool returnsValue, int inArgumentsCount, int outArgumentsCount)
        {
            Blocks = blocks;
            Name = name;
            ReturnsValue = returnsValue;
            InArgumentsCount = inArgumentsCount;
            OutArgumentsCount = outArgumentsCount;
        }
    }
}
