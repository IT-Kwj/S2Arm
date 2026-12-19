using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;

namespace S2A.Services.Tests
{
    public static partial class Program
    {
        // 没数据的 DLC 按真机口径分列不列（DLC-NODATA：D-V5BM / D-JBY6 等 6 份，没数据的 DLC 列给游戏 → 游戏挂载 2002-1002 自 Abort）。期望手写：
        //   1 有目录（列）/ 2 原件里没有数据 -1（不列）/ 3 清单写 4 个文件而目录和镜像都不在（不列）/ 4 只有标准镜像（列）/ 5 文件数读不出（不列）/
        //   6 数据在原件里、解不开 -2（列，仅授权：暗黑2 占位包靠它认出 DLC）。第 6 列 why 有就接在原因后面（2、6 有，其余没有）。
        //   负对照：把 -2 当成不列 → 第 6 项红；把 -1 当成列 → 第 2 项红
        [SoloTest("--aoc-why")]
        private static int AocWhy()
        {
            string d = Path.Combine(Path.GetTempPath(), $"s2a_aoc_why_{Environment.ProcessId}");
            if (Directory.Exists(d)) Directory.Delete(d, true);
            Directory.CreateDirectory(Path.Combine(d, "aoc", "1"));
            File.WriteAllText(Path.Combine(d, "aoc", "4.std"), "x");
            string[] lines = { "idx\ttitle_id\tversion\tfiles\tbytes\twhy", "1\t0100000000001001\t0\t1\t7", "2\t0100000000001002\t0\t-1\t0\t数据内容不在给的文件里", "3\t0100000000001003\t0\t4\t9", "4\t0100000000001004\t0\t2\t9", "5\t0100000000001005\t0\tx\t0", "6\t0100000000001006\t0\t-2\t0\t数据校验不过" };
            var rows = Aoc.Rows(d, lines, 0, 1, 3, 5).Select(r => $"{(Aoc.Listed(r) ? "列" : "不列")} {Aoc.Describe(r)}").ToList();
            var want = new List<(string N, string E)>
            {
                ("有数据", "列 0100000000001001（有数据 1 个文件）"),
                ("原件里没有数据", "不列 0100000000001002（原件里没有数据：数据内容不在给的文件里）"),
                ("清单写有、目录和镜像都不在", "不列 0100000000001003（清单写 4 个文件、数据目录和镜像都不在）"),
                ("只有标准镜像", "列 0100000000001004（有数据 2 个文件）"),
                ("文件数读不出", "不列 0100000000001005（清单的文件数读不出「x」）"),
                ("数据在、解不开", "列 0100000000001006（仅授权：数据在原件里、出包时解不开：数据校验不过）"),
            };
            int bad = rows.Count == want.Count ? 0 : 1;
            for (int i = 0; i < want.Count; i++)
            {
                string got = i < rows.Count ? rows[i] : "没有这一行";
                bool ok = got == want[i].E; if (!ok) bad++;
                Console.WriteLine($"{(ok ? "✓" : "✗")} {want[i].N}：{want[i].E} → {got}");
            }
            try { Directory.Delete(d, true); } catch (IOException) { }
            return bad == 0 ? 0 : 1;
        }
    }
}
