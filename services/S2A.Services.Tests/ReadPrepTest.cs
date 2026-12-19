using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

namespace S2A.Services.Tests
{
    // #2560：GPU 画完还没落回的贴图窗口设着读陷阱，系统调用碰到只得 EFAULT。服务取游戏内存视图的每个入口都要先放行（GuestMemory.ReadPrepHook）。
    //   期望按入口清单手写：每个入口至少放行一次，且放行的就是要的那一段。漏一个入口 = 存档 / 截图 / 发包可能失败或写出旧内容
    public static unsafe partial class Program
    {
        private static readonly List<(ulong Va, ulong Size)> _prepped = new();

        private static void RecordPrep(ulong va, ulong size) => _prepped.Add((va, size));

        [SoloTest("--guest-read-prep")]
        private static int GuestReadPrep()
        {
            byte* g = (byte*)NativeMemory.AlignedAlloc(0x10000, 0x4000);
            ulong va = (ulong)g + 0x100;
            const int N = 0x200;
            GuestMemory.ReadPrepHook = &RecordPrep;
            int bad = 0, n = 0;

            void One(string name, Action<GuestMemory> take, ulong size = N)
            {
                _prepped.Clear();
                take(new GuestMemory());
                bool ok = _prepped.Contains((va, size));
                n++;
                bad += ok ? 0 : 1;
                Console.WriteLine($"{(ok ? "✓" : "✗")} 取游戏内存先放行落回：{name}：期望放行 0x{size:X} 字节 → 放行 {_prepped.Count} 次");
            }

            try
            {
                One("GetSpan", m => m.GetSpan(va, N));
                One("GetSpan 带跟踪（截图服务）", m => m.GetSpan(va, N, true));
                One("GetReadOnlySequence", m => m.GetReadOnlySequence(va, N));
                One("GetReadOnlySequence 带跟踪", m => m.GetReadOnlySequence(va, N, true));
                One("GetWritableRegion", m => m.GetWritableRegion(va, N).Dispose());
                One("GetWritableRegion 带跟踪（读文件进游戏内存）", m => m.GetWritableRegion(va, N, true).Dispose());
                One("Read", m => m.Read(va, new byte[N]));
                One("Read<T>", m => m.Read<ulong>(va), 8);
                One("ReadTracked<T>", m => m.ReadTracked<ulong>(va), 8);
                One("TryReadUnsafe", m => m.TryReadUnsafe(va, N, out _));
                One("Write", m => m.Write(va, new byte[N]));
                One("Write<T>", m => m.Write<ulong>(va, 1), 8);
                One("GetRef<T>", m => m.GetRef<ulong>(va) = 2, 8);
                One("WriteWithRedundancyCheck", m => m.WriteWithRedundancyCheck(va, new byte[N]));
                One("GuestView（传输内存 / NRO）", _ => Host.GuestViewOf(va, N));
            }
            finally
            {
                GuestMemory.ReadPrepHook = null;
                NativeMemory.AlignedFree(g);
            }

            Console.WriteLine($"{(bad == 0 ? "✓" : "✗")} 取游戏内存先放行落回：{n} 个入口，{bad} 个漏");
            return bad + PrepEntries() + PrepPointers() == 0 ? 0 : 1;
        }

        // 入口不手抄：从 GuestMemory 里数出全部「第一个参数是游戏地址」的方法，和上面跑过的、写明理由不用放行的对账。新加一个没登记就红
        private static int PrepEntries()
        {
            string[] covered = ["Read", "ReadTracked", "TryReadUnsafe", "Write", "WriteWithRedundancyCheck", "GetReadOnlySequence", "GetSpan", "GetWritableRegion", "GetRef", "SignalMemoryTracking"];
            Dictionary<string, string> exempt = new()
            {
                ["ReadPrep"] = "放行本身",
                ["WriteUntracked"] = "GPU 侧回写 / 自己写，前面已经过 SignalMemoryTracking",
                ["AudioPoolResident"] = "只登记常驻，不碰内容",
                ["Map"] = "不支持", ["MapForeign"] = "不支持", ["Unmap"] = "不支持", ["Reprotect"] = "不支持",
                ["GetHostRegions"] = "给渲染器的地址换算，内容由图形层读，不进系统调用",
                ["GetPhysicalRegions"] = "只算地址", ["IsMapped"] = "只查映射", ["IsRangeMapped"] = "只查映射",
                ["TrackingReprotect"] = "只改跟踪保护", ["BeginTracking"] = "只登记", ["BeginGranularTracking"] = "只登记", ["BeginSmartGranularTracking"] = "只登记",
            };
            SortedSet<string> found = new(StringComparer.Ordinal);

            foreach (System.Reflection.MethodInfo m in typeof(GuestMemory).GetMethods(System.Reflection.BindingFlags.Public | System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.Static | System.Reflection.BindingFlags.DeclaredOnly))
            {
                System.Reflection.ParameterInfo[] p = m.GetParameters();

                if ((m.IsPublic || m.IsAssembly) && p.Length > 0 && p[0].ParameterType == typeof(ulong) && p[0].Name is "va" or "address")
                {
                    found.Add(m.Name);
                }
            }

            List<string> unknown = new(), gone = new();
            foreach (string f in found) if (Array.IndexOf(covered, f) < 0 && !exempt.ContainsKey(f)) unknown.Add(f);
            foreach (string f in covered) if (!found.Contains(f)) gone.Add(f);
            bool ok = unknown.Count == 0 && gone.Count == 0 && found.Count >= covered.Length;
            Console.WriteLine($"{(ok ? "✓" : "✗")} 取游戏内存的入口对账：扫了 GuestMemory 里 {found.Count} 个，接了放行 {covered.Length} 个、写明不用 {exempt.Count} 个；没登记 {unknown.Count} 个（{string.Join("、", unknown)}）、登记了却没有 {gone.Count} 个（{string.Join("、", gone)}）");
            return ok ? 0 : 1;
        }

        // 不经 GuestMemory、直接把地址当指针包成视图的源码行：逐文件对数，多一行就红
        private static int PrepPointers()
        {
            string dir = System.IO.Path.GetFullPath(System.IO.Path.Combine(AppContext.BaseDirectory, "../../../../S2A.Services"));
            Dictionary<string, (int N, string Why)> known = new()
            {
                ["GuestMemory.cs"] = (8, "入口自己的实现，外层已放行"),
                ["Host.cs"] = (1, "GuestViewOf，已放行"),
                ["HorizonHost.cs"] = (1, "源是宿主应答缓冲，写进游戏那头经 Write"),
                ["NativeSyscall.cs"] = (1, "线程本地区，不会是贴图"),
                ["SnapLog.cs"] = (9, "即时存档的请求日志：存档时已排空 GPU、图形层先落完；恢复时在开局前写"),
            };
            System.Text.RegularExpressions.Regex re = new(@"(Span<byte>|NativeMemoryManager<byte>|UnmanagedMemoryStream)\(\(?(void|byte)\*\)");
            int files = 0, hits = 0, bad = 0;

            foreach (string f in System.IO.Directory.GetFiles(dir, "*.cs", System.IO.SearchOption.AllDirectories))
            {
                string rel = System.IO.Path.GetRelativePath(dir, f);
                if (rel.StartsWith("obj", StringComparison.Ordinal) || rel.StartsWith("bin", StringComparison.Ordinal)) continue;
                files++;
                int c = re.Count(System.IO.File.ReadAllText(f));
                int want = known.TryGetValue(rel, out (int N, string Why) k) ? k.N : 0;
                hits += c;
                if (c == want) continue;
                bad++;
                Console.WriteLine($"✗ 直接把地址当指针包成视图：{rel} 期望 {want} 处 → {c} 处（是游戏内存就改走 GuestMemory；不是就登记并写理由）");
            }

            bool ok = bad == 0 && files > 20;
            Console.WriteLine($"{(ok ? "✓" : "✗")} 直接包成视图的源码行对账：扫了 {files} 个文件、{hits} 处，{bad} 个文件对不上");
            return ok ? 0 : 1;
        }
    }
}
