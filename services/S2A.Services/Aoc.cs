using LibHac.Fs;
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using Path = System.IO.Path;

namespace S2A.Services
{
    // 追加内容（DLC）登记（维护者 10-20：维护者 要暗黑2 认出术士君临 DLC，九款通用）。
    //   出包在游戏数据目录放 aoc.tsv（表头 idx / title_id / version / files / bytes [/ why]，每个 DLC 一行；files = -1 = 原件里没有数据，-2 = 数据在、解不开（仅授权））
    //   与 aoc/<idx>/（该 DLC 数据分区 RomFS 解开后的目录树，仅 files ≥ 0 的有；目录不在时可以是同内容的标准 RomFS 镜像 aoc/<idx>.std）。
    //   按真机口径登记已拥有（aoc:u Count / List 按它回答）：有数据的、和数据在原件里却解不开的（-2，仅授权：暗黑2 占位包要靠它认出 DLC）；
    //   原件里没有数据的（-1）、文件数读不出的、清单写了文件而本机数据目录和镜像都不在的，真机上就是没装，不列——
    //   列了游戏会去挂载、2002-1002 自 Abort（DLC-NODATA：D-V5BM / D-JBY6 等 6 份），不列游戏只是当没有这份 DLC
    //   游戏挂载数据（fs OpenDataStorageByDataId → ContentManager.GetAocDataStorage → S2AHooks.OpenAocDataStorage）：
    //   有数据的从 aoc/<idx>/ 现建 RomFS；仅授权的报红、不给数据（不静默回成功）
    public static class Aoc
    {
        public const string ListFile = "aoc.tsv";

        // 程序号 → 数据目录（null = 没有数据，原因在 _why）
        private static readonly Dictionary<ulong, string> _dirs = new();
        // 程序号 → 没有数据的原因：清单写没有数据（files = -1，出包时没拿到 / 解不开 / 只有授权），和清单写了 N 个文件、本机目录与镜像都不在（换资源包时被清掉、没解全），是两回事
        private static readonly Dictionary<ulong, string> _why = new();

        internal readonly record struct Row(ulong Id, string Dir, string Files, string Why, string Note = null);

        // 清单各行 → 程序号、数据目录、文件数原文、没有数据的原因（null = 有数据）
        internal static List<Row> Rows(string gameDir, string[] lines, int ci, int ct, int cf, int cw = -1)
        {
            List<Row> rows = new();

            for (int n = 1; n < lines.Length; n++)
            {
                string[] c = lines[n].Split('\t');

                if (c.Length <= Math.Max(ci, Math.Max(ct, cf)) || !ulong.TryParse(c[ct].Trim().Replace("0x", ""), NumberStyles.HexNumber, null, out ulong id))
                {
                    continue;
                }

                string dir = Path.Combine(gameDir, "aoc", c[ci].Trim());
                rows.Add(new Row(id, dir, c[cf].Trim(), WhyNoData(c[cf].Trim(), Directory.Exists(dir) || RomFsIndex.StdOf(dir) != null),   // 目录或标准 RomFS 镜像 aoc/<idx>.std
                    cw >= 0 && cw < c.Length && c[cw].Trim().Length > 0 ? c[cw].Trim() : null));   // 出包写的原因（why 列：缺票据 / 缺第几代主密钥 / 不在给的文件里），进登记日志，诊断包里就看得到
            }

            return rows;
        }

        // 列不列给游戏：有数据，或数据在原件里只是解不开（files = -2）
        internal static bool Listed(Row r) => r.Why == null || r.Files == "-2";

        internal static string Describe(Row r)
        {
            string why = r.Why == null ? null : r.Note == null ? r.Why : $"{r.Why}：{r.Note}";
            return $"{r.Id:X16}（{(why == null ? $"有数据 {r.Files} 个文件" : Listed(r) ? $"仅授权：{why}" : why)}）";
        }

        // 一行清单算哪类；null = 有数据
        internal static string WhyNoData(string filesField, bool onDisk)
        {
            if (!int.TryParse(filesField, out int files)) return $"清单的文件数读不出「{filesField}」";
            if (files == -2) return "数据在原件里、出包时解不开";
            if (files < 0) return "原件里没有数据";
            return onDisk ? null : $"清单写 {files} 个文件、数据目录和镜像都不在";
        }

        public static IReadOnlyDictionary<ulong, string> Registered => _dirs;

        internal static void Reset()
        {
            _dirs.Clear();
            _why.Clear();
            Ryujinx.HLE.S2AHooks.OpenAocDataStorage = null;
        }

        // 没有清单、只有 aoc/<序号>/（或 aoc/<序号>.std）时按目录补出清单各行（#3390：鸿蒙 App 内出包解包没传 --aoc-index，
        //   DLC 数据解进 aoc/ 却没写 aoc.tsv，游戏里一个 DLC 都没有；已出的包不用重出）。
        //   程序号 = 本体应用号 + 0x1000 + 序号（同 pack/nx_unpack 写清单时的序号定义），文件数按目录数；镜像形态记 0（有数据，个数不读）
        internal static string[] LinesFromDirs(string gameDir, ulong programId)
        {
            string aoc = Path.Combine(gameDir, "aoc");

            if (programId == 0 || !Directory.Exists(aoc))
            {
                return null;
            }

            SortedDictionary<int, string> rows = new();

            foreach (string e in Directory.EnumerateFileSystemEntries(aoc))
            {
                string name = Path.GetFileName(e);
                bool std = name.EndsWith(".std", StringComparison.Ordinal);
                string stem = std ? name[..^4] : name;

                if (!int.TryParse(stem, NumberStyles.None, CultureInfo.InvariantCulture, out int idx) || idx < 1 || (!std && !Directory.Exists(e)) || rows.ContainsKey(idx))
                {
                    continue;
                }

                int files = std ? 0 : Directory.EnumerateFiles(e, "*", SearchOption.AllDirectories).Count();
                rows[idx] = $"{idx}\t{(programId & ~0xFUL) + 0x1000UL + (ulong)idx:x16}\t0\t{files}\t0";
            }

            return rows.Count == 0 ? null : new[] { "idx\ttitle_id\tversion\tfiles\tbytes" }.Concat(rows.Values).ToArray();
        }

        // 读 aoc.tsv 并登记；返回登记个数（没有清单、也没有 aoc/<序号>/ 回 0）
        public static int Register(string gameDir, ulong programId = 0)
        {
            string list = Path.Combine(gameDir, ListFile);
            string[] lines;

            if (File.Exists(list))
            {
                lines = File.ReadAllLines(list);
            }
            else if ((lines = LinesFromDirs(gameDir, programId)) != null)
            {
                Console.Error.WriteLine($"[S2A DLC] 没有清单 {ListFile}，按 aoc/ 目录补登记 {lines.Length - 1} 个（出包时没写清单的旧包）");
            }
            else
            {
                return 0;
            }

            Ryujinx.HLE.S2AHooks.OpenAocDataStorage = Open;
            string[] head = lines.Length > 0 ? lines[0].Split('\t') : Array.Empty<string>();
            int ci = Array.IndexOf(head, "idx"), ct = Array.IndexOf(head, "title_id"), cf = Array.IndexOf(head, "files");

            if (ci < 0 || ct < 0 || cf < 0)
            {
                Red.Report("DLC 清单表头不对（要 idx / title_id / files）", list);
                return 0;
            }

            List<string> got = new(), skip = new();

            foreach (Row r in Rows(gameDir, lines, ci, ct, cf, Array.IndexOf(head, "why")))
            {
                bool data = r.Why == null;

                if (!Listed(r))
                {
                    skip.Add(Describe(r));
                    continue;
                }

                if (_dirs.TryAdd(r.Id, data ? r.Dir : null))
                {
                    Host.Device.System.ContentManager.AddAocItem(r.Id, data ? r.Dir : list, "", mergedToContainer: true);
                    if (!data) _why[r.Id] = r.Why;
                    got.Add(Describe(r));
                }
            }

            Console.Error.WriteLine($"[S2A DLC] 登记 {got.Count} 个已拥有：{string.Join("、", got)}");
            if (skip.Count > 0) Console.Error.WriteLine($"[S2A DLC] 不列给游戏（同真机没装）{skip.Count} 个：{string.Join("、", skip)}");
            return got.Count;
        }

        private static IStorage Open(ulong id)
        {
            if (!_dirs.TryGetValue(id, out string dir))
            {
                return null;
            }

            if (dir == null)
            {
                Red.Report($"游戏要挂载仅授权 DLC {id:X16} 的数据（{_why.GetValueOrDefault(id, "原因不明")}，不给游戏假数据）", "");
                return null;
            }

            // aoc/<idx>/ 目录在照旧现建；不在、只有 aoc/<idx>.std（标准 RomFS 镜像，同本体 romfs.std）就整个交给游戏
            string std = RomFsIndex.StdOf(dir);
            Console.Error.WriteLine($"[S2A DLC] 挂载 {id:X16} ← {std ?? dir}");
            IStorage data = std != null ? RomFsIndex.OpenStd(std) : Application.RomFsFromDirectory(dir);
            // 资源替换类 mod 同本体走 RomFsMods（#3093：DLC 语音 mod 原先不叠）：DLC 只认 mods/<名>/romfs.<DLC 完整号>/，不认主程序的 romfs/
            return RomFsIndex.ReadLog(RomFsMods.ApplyAtLaunch(data, RomFsMods.AocProgramIndex, id), $"DLC {id:X16}");
        }
    }
}
