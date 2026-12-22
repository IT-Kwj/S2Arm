// 手机端 Frostbite 数据卷（NxshFormats.cs FrostbiteCas，graphics/tools/shbake/frostbite_cas.py 的原生移植）：同一份夹具，解出的字节流与按构造拼出的期望逐字节相同。
//   夹具由 tests/onphone_frostbite_cas_test.sh 按真卷布局造：开头裸数据 + 两份资源（Oodle 替身 / 不压缩 / zlib 块轮换）+ 资源之间夹裸数据与零；
//   期望流 = 各段原文按顺序首尾相接（构造时就有，不跑被测实现）。Oodle 替身同 t_frostbite_cas.py：去掉 8C 0C 块头后逐字节异或 0x5A 再倒序。
// 用法：dotnet FrostbiteCasTest.dll <卷> <期望流> <Oodle 块数> <不压缩块数> <zlib 块数> <随机字节文件>
using System;
using System.IO;
using System.Linq;
using S2A.OnPhone.Common;
using S2A.OnPhone.Extract;

static class T
{
    static int bad;
    static void Ck(bool ok, string what) { Console.WriteLine((ok ? "通 " : "不通 ") + what); if (!ok) bad++; }
    static byte[] Stub(byte[] b, long n) => b.Skip(2).Reverse().Select(x => (byte)(x ^ 0x5A)).ToArray();
    static byte[] NoZstd(byte[] b, long n) => throw new PyValueError("夹具里没有 zstd 块");
    static int Main(string[] a)
    {
        var vol = File.ReadAllBytes(a[0]); var want = File.ReadAllBytes(a[1]); var junk = File.ReadAllBytes(a[5]);
        long no = long.Parse(a[2]), nr = long.Parse(a[3]), nz = long.Parse(a[4]);
        var m = Mem.Of(vol); long n = vol.Length;
        // ① 认卷
        Ck(FrostbiteCas.Recognize("Data/sb/cas_01.cas", m, n) && !FrostbiteCas.Recognize("Data/sb/cas_01.bin", m, n) && !FrostbiteCas.Recognize("x.cas", Mem.Of(junk), junk.Length),
           "① 认卷：.cas 认、同样字节叫 .bin 不认、随机字节叫 .cas 不认");
        // ② 走块：各种类块数与构造相同，解开首尾相接 = 期望流
        var c = new long[5]; var ms = new MemoryStream(); int gaps = 0;
        foreach (var it in FrostbiteCas.Walk(m, n))
        {
            if (it.blk) { c[it.k]++; var b = FrostbiteCas.Decode(m, it, Stub, NoZstd); ms.Write(b, 0, b.Length); }
            else { gaps++; ms.Write(vol, (int)it.o, (int)it.cl); }
        }
        var got = ms.ToArray();
        Ck(c[FrostbiteCas.OODLE] == no && c[FrostbiteCas.RAW] == nr && c[FrostbiteCas.ZLIB] == nz,
           $"② 块数：Oodle {c[FrostbiteCas.OODLE]}/{no}、不压缩 {c[FrostbiteCas.RAW]}/{nr}、zlib {c[FrostbiteCas.ZLIB]}/{nz}（裸数据 {gaps} 段）");
        Ck(got.AsSpan().SequenceEqual(want), $"② 解开首尾相接 {got.Length} 字节 = 期望流 {want.Length} 字节");
        // ③ 分窗：每块一窗、重叠 0x2000，去掉各窗开头的重叠后拼回 = 期望流
        long w0 = FrostbiteCas.WIN, o0 = FrostbiteCas.OVL; FrostbiteCas.WIN = 1; FrostbiteCas.OVL = 0x2000;
        var re = new MemoryStream(); long prev = -1; int nw = 0; long stat = 0;
        foreach (var w in FrostbiteCas.Windows(m, n, Stub, NoZstd, (k, v) => stat += v))
        {
            int skip = prev < 0 ? 0 : (int)Math.Min(FrostbiteCas.OVL, prev); re.Write(w, skip, w.Length - skip); prev = w.Length; nw++;
        }
        FrostbiteCas.WIN = w0; FrostbiteCas.OVL = o0;
        Ck(re.ToArray().AsSpan().SequenceEqual(want), $"③ 每块一窗、重叠 0x2000：{nw} 窗去掉重叠拼回 = 期望流");
        // ④ 没有 Oodle 解码器：抛 PyRuntimeError（CasVisit 按「frostbite_cas 读不了」计，同 Python 没有宿主）
        string why = null;
        try { foreach (var _ in FrostbiteCas.Windows(m, n, (b, k) => throw new PyRuntimeError("没有 Mac 宿主"), NoZstd, (k, v) => { })) { } }
        catch (PyRuntimeError e) { why = e.Message; }
        Ck(why != null, $"④ 没有 Oodle 解码器：抛 PyRuntimeError（{why}）");
        Console.WriteLine(bad == 0 ? "手机端 Frostbite cas 单测全过" : $"手机端 Frostbite cas 单测 {bad} 项不通");
        return bad == 0 ? 0 : 1;
    }
}
