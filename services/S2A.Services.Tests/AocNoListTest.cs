// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
using LibHac;
using LibHac.Fs;
using LibHac.Tools.FsSystem.RomFs;
using System;
using System.IO;
using System.Linq;
using Path = System.IO.Path;

namespace S2A.Services.Tests
{
    // 没有 DLC 清单 aoc.tsv、只有 aoc/<序号>/ 的旧包（#3390：鸿蒙 App 内出包解包没传 --aoc-index）：Aoc.Register 按目录补登记。
    //   期望值不跑被测实现：程序号按「本体应用号 + 0x1000 + 序号」手算（这款本体 01007EF00011E000 → 1 号 F001、2 号 F002），
    //   文件内容是本测写下的固定字节
    public static unsafe partial class Program
    {
        [SoloTest("--aoc-no-list", Booted = true)]
        static void AocNoList()
        {
            const ulong App = 0x01007EF00011E000UL;
            string root = Path.Combine(Path.GetTempPath(), $"s2a_aoc_nolist_{Environment.ProcessId}");
            string game = Path.Combine(root, "game");
            static string Read(IStorage image, string path)
            {
                if (image == null) return "无镜像";
                var fs = new RomFsFileSystem(image);
                if (!fs.FileTable.TryOpenFile(path, out RomFileInfo info)) return "没有";
                byte[] b = new byte[info.Length];
                Result r = image.Read(fs.Header.DataOffset + info.Offset, b);
                if (r.IsFailure()) return r.ToString();
                return b.Length == 0 ? "0" : Array.TrueForAll(b, x => x == b[0]) ? $"{b.Length}×0x{b[0]:X2}" : $"{b.Length} 内容不齐";
            }
            string Ids() => string.Join(" ", Aoc.Registered.Keys.OrderBy(k => k).Select(k => k.ToString("X16")));
            void Fresh() { Aoc.Reset(); Host.Device.System.ContentManager.ClearAocData(); }
            try
            {
                if (Directory.Exists(root)) Directory.Delete(root, true);
                RomFsModsFixture.Put(Path.Combine(game, "aoc", "1"), "a.bin", 100, 0x11);
                RomFsModsFixture.Put(Path.Combine(game, "aoc", "1"), "sub/b.bin", 30, 0x12);
                RomFsModsFixture.Put(Path.Combine(game, "aoc", "2"), "c.bin", 20, 0x21);
                RomFsModsFixture.Put(Path.Combine(game, "aoc", "x"), "d.bin", 10, 0x31);   // 不是序号：不认

                Fresh();
                int n = Aoc.Register(game, App);
                IStorage dlc1 = Ryujinx.HLE.S2AHooks.OpenAocDataStorage?.Invoke(App + 0x1000 + 1);
                Check("① 没有清单、有 aoc/1 aoc/2 aoc/x：登记个数 / 程序号 / 1 号 a.bin",
                      "2 / 01007EF00011F001 01007EF00011F002 / 100×0x11",
                      $"{n} / {Ids()} / {Read(dlc1, "/a.bin")}");

                Fresh();
                n = Aoc.Register(game, App + 1);
                Check("② 多程序款（程序号低 4 位非 0）：DLC 号照本体应用号算", "2 / 01007EF00011F001 01007EF00011F002", $"{n} / {Ids()}");

                Fresh();
                Check("③ 不给程序号：同原先，没有清单就不登记", "0", $"{Aoc.Register(game)}");

                Fresh();
                File.WriteAllText(Path.Combine(game, "aoc.tsv"), $"idx\ttitle_id\tversion\tfiles\tbytes\n1\t{App + 0x1001:x16}\t0\t2\t130\n");
                n = Aoc.Register(game, App);
                Check("④ 有清单：照清单（只 1 号），不按目录补", "1 / 01007EF00011F001", $"{n} / {Ids()}");
            }
            finally
            {
                Fresh();
                try { Directory.Delete(root, true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
            }
        }
    }
}
