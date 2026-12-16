namespace Ryujinx.Graphics.Shader
{
    /// <summary>
    /// S2A：整池贴图的已读标记缓冲合同（着色器写、宿主在命令完成后读，nvn_tex_reclaim.h）。
    /// 句柄追不到槽、按编号读整个贴图池的取样（BindlessElimination 整池回退）在读之前把 <c>data[编号]</c> 写成 1；
    /// 按整数坐标取纹素 / 取尺寸 / 取级数这类「要原尺寸才对」的读，另把 <c>data[ExactBase + 编号]</c> 写成 1。
    /// 宿主据前者记每个编号最近被读的时刻（闲置久的副本可放、放了的被读到 = 缺页），据后者认出不能换低精度替身的贴图。
    /// 写同一个常量，不读旧值、不用原子：同一字被多个调用同时写也只会是 1。宿主读完把非 0 的字清回 0。
    /// </summary>
    public static class S2APoolReadMark
    {
        /// <summary>贴图编号的上界（句柄低 20 位）。</summary>
        public const int Ids = 1 << 20;

        /// <summary>「要原尺寸」标记区的起点（字）。</summary>
        public const int ExactBase = Ids;

        /// <summary>缓冲字数（两区）。</summary>
        public const int Words = 2 * Ids;
    }
}
