using LibHac.Common;
using LibHac.Fs;
using LibHac.Fs.Shim;
using LibHac.Ns;
using Ryujinx.Common.Configuration;
using Ryujinx.HLE.FileSystem;
using Ryujinx.HLE.HOS;
using System;
using System.IO;
using System.Linq;
using Path = System.IO.Path;

namespace S2A.Services.Tests
{
    public static partial class Program
    {
        // 孤儿存档元数据（12-18 安卓起局 2002-1002，D-4FA9 同签名）：存档恢复 / 导入只换 save 树与索引、saveMeta 留着，
        //   索引回到旧版后新存档重用旧号，建元数据撞上旧文件 → LibHac 撤掉索引项、上层 EnsureApplicationSaveData 把 PathAlreadyExists 当成功，
        //   游戏随后按程序号找存档拿到 TargetNotFound。修法：起服前删 saveMeta/<号> 里 save/<号> 不在的（S2ASaveDataFileSystemCreator.SweepOrphanSaveMeta）。
        // 判据（真 LibHac 服务端 + 主机文件 + 苹果事务原语，同真机；期望按 LibHac 语义手写）：
        //   ① 起服之后才放孤儿元数据（清理已跑过 = 改前的样子）：补存档回成功，但按程序号找不到存档（TargetNotFound）——复现机制
        //   ② 重起服（清理跑）：放的孤儿元数据目录全没了；补存档后按程序号找得到，它的元数据目录在
        //   ③ 再重起服：有存档的元数据目录不删
        [SoloTest("--save-meta-orphan")]
        internal static int SaveMetaOrphan()
        {
            string root = Path.Combine(Path.GetTempPath(), $"s2a-save-meta-{Guid.NewGuid():N}");
            var prev = S2AHostFileSystem.Transaction;
            int bad = 0;
            void Check(bool ok, string what, string expect, string got)
            {
                bad += ok ? 0 : 1;
                Console.WriteLine($"{(ok ? "通" : "不通")} {what}：期望 {expect} → 实得 {got}");
            }

            try
            {
                Directory.CreateDirectory(root);
                AppDataManager.Initialize(root);
                if (AppDataManager.BaseDirPath != root) throw new InvalidOperationException("测试数据根目录未生效");
                S2AHostFileSystem.Transaction = new S2A.Apple.SaveCommit.AppleHostDirectoryTransaction();

                var app = new LibHac.Ncm.ApplicationId(0x0100000000ABD000);
                var user = new LibHac.Account.Uid(1, 2);
                var nacp = new BlitStruct<ApplicationControlProperty>(1);
                nacp.Value.UserAccountSaveDataSize = 0x4000;
                nacp.Value.UserAccountSaveDataJournalSize = 0x4000;
                nacp.Value.SaveDataOwnerId = app.Value;
                SaveDataFilter filter = SaveDataFilter.Make(programId: app.Value, saveType: SaveDataType.Account, userId: default, saveDataId: default, index: default);
                string metaRoot = Path.Combine(root, "bis", "user", "saveMeta");
                // 新服务端索引从 0 发号，头几次发的号在 1..16 里：每个都放一份旧元数据（账号存档的元数据类型 1 = 缩略图）
                ulong[] planted = Enumerable.Range(1, 16).Select(i => (ulong)i).ToArray();
                string MetaDir(ulong id) => Path.Combine(metaRoot, id.ToString("x16"));

                LibHac.Result Ensure(LibHacHorizonManager h) => h.RyujinxClient.Fs.EnsureApplicationSaveData(out _, app, in nacp.Value, in user);
                LibHac.Result Find(LibHacHorizonManager h, out SaveDataInfo info) => h.RyujinxClient.Fs.FindSaveDataWithFilter(out info, SaveDataSpaceId.User, in filter);
                LibHacHorizonManager Boot(VirtualFileSystem v)
                {
                    var h = new LibHacHorizonManager();
                    h.InitializeFsServer(v);
                    h.InitializeArpServer();
                    h.InitializeBcatServer();
                    h.InitializeSystemClients();
                    return h;
                }

                // ①
                using (VirtualFileSystem vfs = VirtualFileSystem.CreateInstance())
                using (LibHacHorizonManager h = Boot(vfs))
                {
                    foreach (ulong id in planted)
                    {
                        Directory.CreateDirectory(MetaDir(id));
                        File.WriteAllBytes(Path.Combine(MetaDir(id), "00000001.meta"), new byte[32]);
                    }
                    LibHac.Result e = Ensure(h);
                    Check(e.IsSuccess(), "① 起服后放孤儿元数据，补账号存档", "成功（PathAlreadyExists 被上层当成已存在）", e.ToStringWithName());
                    LibHac.Result f = Find(h, out _);
                    Check(ResultFs.TargetNotFound.Includes(f), "① 按程序号找刚补的存档", "TargetNotFound（索引项被撤掉）", f.ToStringWithName());
                }

                // ②
                ulong found = 0;
                using (VirtualFileSystem vfs = VirtualFileSystem.CreateInstance())
                using (LibHacHorizonManager h = Boot(vfs))
                {
                    int left = planted.Count(id => Directory.Exists(MetaDir(id)));
                    Check(left == 0, "② 重起服后放过的孤儿元数据目录", "0 个", $"{left} 个");
                    LibHac.Result e = Ensure(h);
                    Check(e.IsSuccess(), "② 补账号存档", "成功", e.ToStringWithName());
                    LibHac.Result f = Find(h, out SaveDataInfo info);
                    found = f.IsSuccess() ? info.SaveDataId : 0;
                    Check(f.IsSuccess(), "② 按程序号找存档", "找得到", f.ToStringWithName());
                    Check(found != 0 && Directory.Exists(MetaDir(found)), "② 找到的存档有元数据目录", "在", found == 0 ? "没找到存档" : Directory.Exists(MetaDir(found)) ? "在" : "不在");
                }

                // ③
                using (VirtualFileSystem vfs = VirtualFileSystem.CreateInstance())
                using (LibHacHorizonManager h = Boot(vfs))
                {
                    bool kept = found != 0 && Directory.Exists(MetaDir(found)) && File.Exists(Path.Combine(MetaDir(found), "00000001.meta"));
                    Check(kept, "③ 再重起服，有存档的元数据", "留着", kept ? "留着" : "没了");
                    LibHac.Result f = Find(h, out SaveDataInfo info);
                    Check(f.IsSuccess() && info.SaveDataId == found, "③ 重起服后按程序号找存档", $"找得到、号 {found:x16}", f.IsSuccess() ? $"号 {info.SaveDataId:x16}" : f.ToStringWithName());
                }

                return bad == 0 ? 0 : 1;
            }
            catch (Exception e) { Console.Error.WriteLine(e); return 1; }
            finally
            {
                S2AHostFileSystem.Transaction = prev;
                try { if (Directory.Exists(root)) Directory.Delete(root, true); } catch (IOException) { }
            }
        }
    }
}
