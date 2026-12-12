// 抽取库大缓冲不进 GC 堆：在出包分堆档（DOTNET_GCHeapHardLimitSOH/LOH/POH，无前缀十六进制）下，
//   nso：约 150 MiB（> POH 128 MiB）的 NSO 镜像（一段不压缩 + 两段 LZ4、段间留空）经 NsoFile 出镜像；
//   read：210 MiB 文件整读（走映射）、200 MiB 段读（读进原生内存）、越过文件尾的读（截短）。
// 期望字节全按构造公式逐字节另算（不跑被测实现）；LZ4 块按格式手拼（16 字面量 + 一个距离 16 的长回溯 + 16 字面量收尾）。
// 用法：dotnet SplitMemTest.dll nso|read <空目录>；首行打印 GC 自报的可用上限，脚本据此核分堆档真生效。
using System;
using System.IO;
using System.Reflection;
using System.Runtime.ExceptionServices;
using S2A.OnPhone.Extract;

static class T
{
    static int bad;
    const long MiB = 1 << 20;
    static void Check(bool ok, string name) { if (!ok) bad++; Console.WriteLine($"{(ok ? "通" : "不通")} {name}"); }

    static byte S0(long j) => (byte)(j * 13 + (j >> 12));
    static byte R(long j) => (byte)(j * 31 + (j >> 13));
    static byte[] Pat(int seed) { var p = new byte[16]; for (int k = 0; k < 16; k++) p[k] = (byte)(seed * 37 + k * 11 + 1); return p; }
    static void Ext(Stream s, long v) { while (v >= 255) { s.WriteByte(255); v -= 255; } s.WriteByte((byte)v); }
    /// 输出 = pat 重复到长 L（16 的倍数）
    static byte[] Lz4Repeat(byte[] pat, long L)
    {
        var s = new MemoryStream();
        s.WriteByte(0xFF); Ext(s, 16 - 15); s.Write(pat); s.WriteByte(16); s.WriteByte(0); Ext(s, (L - 32 - 4) - 15);
        s.WriteByte(0xF0); Ext(s, 16 - 15); s.Write(pat);
        return s.ToArray();
    }

    static void Nso(string dir)
    {
        long sz0 = 40 * MiB, sz1 = 20 * MiB, sz2 = 90 * MiB;
        long mo1 = sz0 + 0x1000, mo2 = mo1 + sz1 + 0x3000, total = mo2 + sz2;
        byte[] p1 = Pat(1), p2 = Pat(2), c1 = Lz4Repeat(p1, sz1), c2 = Lz4Repeat(p2, sz2);
        long[] fo = { 0x100, 0x100 + sz0, 0x100 + sz0 + c1.Length }, mo = { 0, mo1, mo2 }, sz = { sz0, sz1, sz2 }, csz = { sz0, c1.Length, c2.Length };
        string path = Path.Combine(dir, "main");
        using (var f = File.Create(path))
        {
            var h = new byte[0x100]; "NSO0"u8.CopyTo(h);
            BitConverter.TryWriteBytes(h.AsSpan(0xc), 0b110u);   // 段 1、2 压缩，段 0 不压缩
            for (int i = 0; i < 3; i++)
            {
                BitConverter.TryWriteBytes(h.AsSpan(0x10 + i * 0x10), (uint)fo[i]); BitConverter.TryWriteBytes(h.AsSpan(0x14 + i * 0x10), (uint)mo[i]);
                BitConverter.TryWriteBytes(h.AsSpan(0x18 + i * 0x10), (uint)sz[i]); BitConverter.TryWriteBytes(h.AsSpan(0x60 + i * 4), (uint)csz[i]);
            }
            f.Write(h);
            var buf = new byte[MiB];
            for (long o = 0; o < sz0; o += MiB) { for (int k = 0; k < MiB; k++) buf[k] = S0(o + k); f.Write(buf); }
            f.Write(c1); f.Write(c2);
        }
        var mi = typeof(ShaderSplit).GetMethod("NsoFile", BindingFlags.NonPublic | BindingFlags.Static);
        Mem m;
        try { m = (Mem)mi.Invoke(null, new object[] { path }); }
        catch (TargetInvocationException e) { ExceptionDispatchInfo.Capture(e.InnerException).Throw(); throw; }
        Check(m.N == total, $"镜像长 {m.N}（期望 {total}）");
        Check(m.Own is NativeMem, $"镜像持有者 {m.Own?.GetType().Name}（期望 NativeMem）");
        var s = m.Span; long at = -1;
        for (long j = 0; j < total && at < 0; j++)
        {
            byte want = j < sz0 ? S0(j) : j >= mo1 && j < mo1 + sz1 ? p1[(j - mo1) % 16] : j >= mo2 ? p2[(j - mo2) % 16] : (byte)0;
            if (s[(int)j] != want) at = j;
        }
        Check(at < 0, $"镜像逐字节 = 公式（段 0 原样、段 1/2 解压、段间 0；首个不符 {at}）");
        GC.KeepAlive(m.Own);
    }

    static void Same(Mem m, long off, long n, string name)
    {
        Check(m.N == n, $"{name} 长 {m.N}（期望 {n}）");
        var s = m.Span; long at = -1;
        for (long j = 0; j < s.Length && at < 0; j++) if (s[(int)j] != R(off + j)) at = j;
        Check(at < 0, $"{name} 逐字节 = 公式（首个不符 {at}）");
        GC.KeepAlive(m.Own);
    }

    static void Read(string dir)
    {
        long size = 210 * MiB; string path = Path.Combine(dir, "big.bin");
        using (var f = File.Create(path))
        {
            var buf = new byte[MiB];
            for (long o = 0; o < size; o += MiB) { for (int k = 0; k < MiB; k++) buf[k] = R(o + k); f.Write(buf); }
        }
        long off = 5 * MiB + 3, n = 200 * MiB;
        var part = Vfs.Read(path, off, n);
        Check(part.Own is NativeMem, $"段读持有者 {part.Own?.GetType().Name}（期望 NativeMem）");
        Same(part, off, n, "段读 200 MiB");
        var whole = Vfs.Read(path);
        Check(whole.Own is MappedView, $"整读持有者 {whole.Own?.GetType().Name}（期望 MappedView）");
        Same(whole, 0, size, "整读 210 MiB");
        Same(Vfs.Read(path, size - 10, 100), size - 10, 10, "越过文件尾的读");
    }

    static int Main(string[] a)
    {
        Console.WriteLine($"avail={GC.GetGCMemoryInfo().TotalAvailableMemoryBytes}");
        if (a.Length != 2) { Console.Error.WriteLine("用法：SplitMemTest nso|read <空目录>"); return 2; }
        try { if (a[0] == "nso") Nso(a[1]); else if (a[0] == "read") Read(a[1]); else return 2; }
        catch (OutOfMemoryException e)
        {
            // 接住再打：不接时运行时在 POH 满的状态下只吐「Out of memory.」就中止，看不到是哪一笔分配
            Console.WriteLine($"{e.GetType().FullName}: {e.Message}");
            foreach (var l in (e.StackTrace ?? "").Split('\n')[..Math.Min(6, (e.StackTrace ?? "").Split('\n').Length)]) Console.WriteLine(l.TrimEnd());
            return 3;
        }
        Console.WriteLine(bad == 0 ? "全通" : $"不通 {bad} 项");
        return bad == 0 ? 0 : 1;
    }
}
