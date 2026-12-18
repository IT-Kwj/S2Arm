using LibHac.Fs.Fsa;
using LibHac.Fs.Shim;
using System;
using System.IO;
using System.Linq;
using AccountManager = Ryujinx.HLE.HOS.Services.Account.Acc.AccountManager;

namespace S2A.Services.Tests
{
    // 存档位置里放着存档管理导出的 .s2asave（#2216，SaveFolder.cs IsBackup）：它是备份包、不是原生存档。
    //   真 Horizon 存档服务、合成程序号（不要游戏数据，同 LocalPlayerTest）。期望按规则手写：起局不因它读入、不拿它当存档、退出写回不删它
    public static partial class Program
    {
        [SoloTest("--save-folder-backup", Booted = true)]
        private static void SaveFolderBackup()
        {
            const ulong Pid = 0x0100000000221600;
            var acc = Host.Device.System.AccountManager;
            var hc = Host.Device.System.LibHacHorizonManager.RyujinxClient;
            string t = Path.Combine(Path.GetTempPath(), $"s2a_savefolder_backup_{Environment.ProcessId}");
            if (Directory.Exists(t)) Directory.Delete(t, true);
            string folder = Path.Combine(t, "SaveData"), state = Path.Combine(Ryujinx.Common.Configuration.AppDataManager.BaseDirPath, SaveFolder.StateFile);
            string bakF = Path.Combine(folder, "备份.s2asave");
            byte[] bak = [0x50, 0x4b, 3, 4, 8, 8, 8];
            acc.OpenUser(AccountManager.DefaultUserId);
            Environment.SetEnvironmentVariable("S2A_SAVE_FOLDER", folder);
            string Dir(string name, params (string rel, byte[] data)[] files)
            {
                string d = Path.Combine(t, name);
                if (Directory.Exists(d)) Directory.Delete(d, true);
                foreach (var (rel, data) in files) { string f = Path.Combine(d, rel); Directory.CreateDirectory(Path.GetDirectoryName(f)); File.WriteAllBytes(f, data); }
                return d;
            }
            string Read(string path)
            {
                var u = acc.LastOpenedUser.UserId;
                if (hc.Fs.MountSaveData("s2asb"u8, new LibHac.Ncm.ApplicationId(Pid), new LibHac.Fs.UserId((ulong)u.High, (ulong)u.Low)).IsFailure()) return "无存档";
                try
                {
                    if (hc.Fs.OpenFile(out LibHac.Fs.FileHandle h, System.Text.Encoding.UTF8.GetBytes("s2asb:/" + path + "\0"), LibHac.Fs.OpenMode.Read).IsFailure()) return "缺";
                    hc.Fs.GetFileSize(out long size, h).ThrowIfFailure();
                    byte[] buf = new byte[size]; hc.Fs.ReadFile(h, 0, buf).ThrowIfFailure(); hc.Fs.CloseFile(h);
                    return string.Join(",", buf);
                }
                finally { hc.Fs.Unmount("s2asb"u8); }
            }
            void Played(byte b) => Saves.SeedFrom(Host.Device, Pid, [("account", Dir("played", ("game.sav", [b])))]);   // 游戏存了一次
            void Launch()
            {
                SaveFolder.SelectUser(Host.Device, Pid);
                Ryujinx.HLE.Loaders.Processes.ProcessLoaderHelper.EnsureSaveData(Host.Device, new LibHac.Ncm.ApplicationId(Pid),
                    new LibHac.Common.BlitStruct<LibHac.Ns.ApplicationControlProperty>(1)).ThrowIfFailure();
                SaveFolder.ReadIn(Host.Device, Pid);
            }
            string Out(string rel) => File.Exists(Path.Combine(folder, rel)) ? string.Join(",", File.ReadAllBytes(Path.Combine(folder, rel))) : "缺";
            string Bak() => File.Exists(bakF) && File.ReadAllBytes(bakF).AsSpan().SequenceEqual(bak) ? "在" : "没了";
            File.Delete(state);

            // ① 第 1 局存 5、正常退出写回；第 2 局存 9、被系统结束（没写回）；玩家放进备份包；第 3 局
            Launch(); Played(5); SaveFolder.WriteBack(Host.Device);
            Launch(); Played(9);
            File.WriteAllBytes(bakF, bak);
            Launch();
            string r1 = Read("game.sav");
            SaveFolder.WriteBack(Host.Device);
            Check("放进备份包：没写回的进度不被上次写回的旧档盖掉；写回带着新进度、备份包还在", "起局 9；写回 9、备份包在", $"起局 {r1}；写回 {Out("save/game.sav")}、备份包{Bak()}");
            Launch(); string r1b = Read("game.sav");
            Check("写回后再起局：照旧不读入", "9", r1b);

            // ② 存档位置里只有备份包（玩家清空了它，只放备份）
            Directory.Delete(folder, true); Directory.CreateDirectory(folder); File.WriteAllBytes(bakF, bak); File.Delete(state);
            Launch();
            string r2 = Read("game.sav"), r2j = Read("备份.s2asave");
            SaveFolder.WriteBack(Host.Device);
            Check("只有备份包：当前存档不动、备份包没当成存档文件；写回后备份包还在", "存档 9、存档里没有备份包；写回 9、备份包在", $"存档 {r2}、存档里{(r2j == "缺" ? "没有备份包" : "有备份包 " + r2j)}；写回 {Out("save/game.sav")}、备份包{Bak()}");

            // ③ 旧版把备份包算进摘要记下的（读入后没正常退出）：升级后第一次起局沿用当前存档，记录改成新格式
            Dir("SaveData", ("save/game.sav", [5]), ("备份.s2asave", bak));
            File.WriteAllText(state, OldDigest(folder));
            Launch();
            Check("旧记录算了备份包：沿用当前存档、记录改成新格式", "9、新格式", $"{Read("game.sav")}、{(File.ReadAllText(state).Trim() == SaveFolder.Mark(folder) ? "新格式" : "旧格式")}");

            // ④ 裸存档旁边放着备份包：存档照常读入，备份包不进游戏存档；⑤ 对照：真放了新存档照常读入
            Dir("SaveData", ("game.sav", [4]), ("备份.s2asave", bak));
            Launch();
            Check("裸存档旁边有备份包：读入存档、备份包不进游戏存档", "4、缺", $"{Read("game.sav")}、{Read("备份.s2asave")}");
            Dir("SaveData", ("save/game.sav", [7]));
            Launch();
            Check("对照：真放了新存档照常读入", "7", Read("game.sav"));

            // ⑥ 崩溃没写回 + 固定结构旁边放了不认识的文件（不是 .s2asave）：不换存档、写回带着它；拿走它也不算放了新存档
            Dir("SaveData", ("save/game.sav", [5])); File.Delete(state);
            Launch(); SaveFolder.WriteBack(Host.Device);
            Launch(); Played(9);
            File.WriteAllBytes(Path.Combine(folder, "说明.txt"), [1, 2]);
            Launch(); string r6 = Read("game.sav"); SaveFolder.WriteBack(Host.Device); string t6 = Out("说明.txt");
            Launch(); Played(8); File.Delete(Path.Combine(folder, "说明.txt"));
            Launch(); string r6b = Read("game.sav");
            Check("崩溃没写回 + 旁边放了不认识的文件：不换存档、写回带着；拿走它也不换", "9、文件 1,2、拿走后 8", $"{r6}、文件 {t6}、拿走后 {r6b}");

            // ⑦ 备份包放进 save/ 子目录、原来的存档文件被玩家删了（D-PGH3）：当前存档不动、备份包还在
            Dir("SaveData", ("save/备份.s2asave", bak)); 
            Launch(); string r7 = Read("game.sav"); SaveFolder.WriteBack(Host.Device);
            Check("备份包放进 save/ 顶掉了存档文件：当前存档不动、备份包还在", "8、备份包在", $"{r7}、备份包{(Out("save/备份.s2asave") == string.Join(",", bak) ? "在" : "没了")}");

            // ⑧ 只有一个认不出的文件：不当存档，原样留着
            Dir("SaveData", ("笔记.txt", [3])); File.Delete(state); long red8 = Red.Total;
            Launch(); string r8 = Read("game.sav"); SaveFolder.WriteBack(Host.Device);
            Check("只有一个认不出的文件：不当存档、原样留着", "8、文件 3、报红 +1", $"{r8}、文件 {Out("笔记.txt")}、报红 +{Red.Total - red8}");
            Dir("SaveData", ("game.sav", [6])); File.Delete(state);
            Launch();
            Check("对照：只有一个文件、名字是这款存档里的，照常读入", "6", Read("game.sav"));

            // ⑩ save/ 被拿走、只剩 user（用户号文件；30 天诊断里 5 份整棵存档被换成它）：不当存档；游戏存档里已经被它污染过也一样
            string uid = acc.LastOpenedUser.UserId.ToString();
            Played(8); Dir("SaveData", ("user", System.Text.Encoding.ASCII.GetBytes(uid))); File.Delete(state);
            Launch(); string r10 = Read("game.sav"); SaveFolder.WriteBack(Host.Device);
            string save10 = Out("save/game.sav");
            Saves.SeedFrom(Host.Device, Pid, [("account", Dir("polluted", ("game.sav", [8]), ("user", System.Text.Encoding.ASCII.GetBytes(uid))))]);
            Dir("SaveData", ("user", System.Text.Encoding.ASCII.GetBytes(uid))); File.Delete(state);
            Launch(); string r10b = Read("game.sav");
            Check("save/ 没了只剩 user：不当存档（游戏存档里已有 user 也一样）", "8、8", $"{r10}、{r10b}");

            // ⑪ 换文件中途起局（save/ 拿走了还没放新的）：这局不换、退出不写回；放好新存档后的下一局照常读入
            Played(8); Dir("SaveData", ("save/game.sav", [8]), ("user", System.Text.Encoding.ASCII.GetBytes(uid))); File.Delete(state); Launch(); SaveFolder.WriteBack(Host.Device);
            Directory.Delete(Path.Combine(folder, "save"), true);
            Launch(); string r11 = Read("game.sav"); Played(9); SaveFolder.WriteBack(Host.Device);
            string back11 = Out("save/game.sav");
            Directory.CreateDirectory(Path.Combine(folder, "save")); File.WriteAllBytes(Path.Combine(folder, "save", "game.sav"), [7]);
            Launch(); string r11b = Read("game.sav");
            Check("换文件中途起局：这局不换、退出不写回；放好后的下一局照常读入", "8、不写回、7", $"{r11}、{(back11 == "缺" ? "不写回" : "写回 " + back11)}、{r11b}");

            // ⑫ 从备份恢复之后起局（恢复 = 存档管理直接换当前存档，不动存档位置）：上一局没写回也不被存档位置里的旧档再盖
            Dir("SaveData", ("save/game.sav", [5])); File.Delete(state); Launch(); SaveFolder.WriteBack(Host.Device);
            Launch(); Played(9);                                   // 没写回
            File.WriteAllBytes(bakF, bak); Launch(); Played(3);     // 放了备份包、起局、又没写回
            File.Delete(bakF); Played(6);                           // 拿走备份包、恢复成 6
            Launch(); string r12 = Read("game.sav");
            Check("恢复之后起局：不被存档位置里的旧档再盖（备份包放过又拿走、两局没写回）", "6", r12);
            //    旧版（0.6.12）留下的、算了备份包的记录，备份包又已拿走：认不出来，第一次起局会读入存档位置里的那份（现状，钉住）；
            //    先正常起一局再退出，记录就换成新写法，这之后恢复、起局都不再被盖（给玩家的步骤按这个顺序）
            Dir("SaveData", ("save/game.sav", [5]), ("备份.s2asave", bak)); File.WriteAllText(state, OldDigest(folder)); File.Delete(bakF);
            Played(6); Launch(); string r12a = Read("game.sav"); SaveFolder.WriteBack(Host.Device);
            Played(6); Launch(); string r12b = Read("game.sav");
            Check("旧版记录 + 备份包已拿走：先正常起一局再退出，之后恢复不再被盖", "第一次 5、之后 6", $"第一次 {r12a}、之后 {r12b}");

            // ⑨ 读入换存档后「上一份」留的是换之前的；游戏再存一次就被顶掉（现状，钉住：要不要多留一代另议）
            Played(1); Dir("SaveData", ("save/game.sav", [7])); File.Delete(state); Launch();
            string Prev()
            {
                string save = Directory.EnumerateDirectories(Path.Combine(Ryujinx.Common.Configuration.AppDataManager.BaseDirPath, "bis", "user", "save")).OrderBy(d => d, StringComparer.Ordinal)
                    .Where(d => File.Exists(Path.Combine(d, "0", "game.sav"))).LastOrDefault();
                string f = save == null ? null : Path.Combine(save, Ryujinx.HLE.FileSystem.S2ASaveTransaction.PreviousDir, "game.sav");
                return f != null && File.Exists(f) ? string.Join(",", File.ReadAllBytes(f)) : "缺";
            }
            string p1 = Prev(); Played(2); string p2 = Prev();
            Check("读入换存档后上一份 = 换之前的；游戏再存一次上一份就变了", "1 → 7", $"{p1} → {p2}");

            // ⑬ 安卓：其他模拟器 / 工具的存档导入（#3268）：S2A_SAVE_IMPORT_FOLDER 指向的待读目录按同一套识别读入当前存档，读成功删掉待读目录；
            //    认不出时保留目录并写原因；Folder() 不启用写回镜像（安卓常规对局仍只在数据根里存）
            {
                string pending = Path.Combine(t, "android-pending-import");
                Dir("android-pending-import", ("game.sav", [6]));
                Environment.SetEnvironmentVariable("S2A_SAVE_FOLDER", null);
                Environment.SetEnvironmentVariable(SaveFolder.PendingImportEnv, pending);
                SaveFolder.ReadPendingImport(Host.Device, Pid);
                string okRead = Read("game.sav");
                bool cleaned = !Directory.Exists(pending);
                Dir("android-pending-import", ("cheats/a.txt", [1]));
                long redP = Red.Total;
                SaveFolder.ReadPendingImport(Host.Device, Pid);
                string problemPath = Path.Combine(Ryujinx.Common.Configuration.AppDataManager.BaseDirPath, SaveFolder.ProblemFile);
                string whyP = File.Exists(problemPath) ? File.ReadAllText(problemPath) : "无";
                bool kept = Directory.Exists(pending) && File.Exists(Path.Combine(pending, "cheats/a.txt"));
                Environment.SetEnvironmentVariable(SaveFolder.PendingImportEnv, null);
                Check("安卓待读存档导入：读入并清理 / 认不出保留并报红、不写回镜像", "6、已清理；放进来的是金手指（cheats），不是存档、True、报红 +1、Folder 无",
                    $"{okRead}、{(cleaned ? "已清理" : "还在")}；{whyP}、{kept}、报红 +{Red.Total - redP}、Folder {(SaveFolder.Folder() == null ? "无" : "有")}");
                File.Delete(problemPath);
            }

            Environment.SetEnvironmentVariable("S2A_SAVE_FOLDER", null);
            File.Delete(state);
            Directory.Delete(t, true);

            // 旧版摘要（把备份包也算进去）的写法，照 v0.6.12 手抄，不调被测实现
            static string OldDigest(string dir)
            {
                var sb = new System.Text.StringBuilder();
                foreach (string rel in Directory.EnumerateFiles(dir, "*", SearchOption.AllDirectories).Select(f => Path.GetRelativePath(dir, f)).OrderBy(x => x, StringComparer.Ordinal))
                {
                    byte[] b = File.ReadAllBytes(Path.Combine(dir, rel));
                    sb.Append(rel).Append('\t').Append(b.Length).Append('\t').Append(Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(b))).Append('\n');
                }
                return Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(sb.ToString())));
            }
        }
    }
}
