using LibHac.Fs;
using LibHac.Fs.Fsa;
using LibHac.Fs.Shim;
using Ryujinx.Common.Configuration;
using Ryujinx.HLE.FileSystem;
using Ryujinx.HLE.HOS;
using System;
using System.IO;
using System.Text;
using Path = System.IO.Path;

namespace S2A.Services.Tests
{
    public static partial class Program
    {
        // 存档写一次的托管分配（12-17 真机拆账：游戏隔十几秒写一次存档，IFile.Write 每次 1–2 MB 进托管堆，占分配闸门窗口 57%）。
        //   定因：存档事务层（S2ASaveCommit 的文件包装 DoWrite）把游戏缓冲拷一份再写，副本原从 ArrayPool.Shared 租——1.29 MB 租到 2 MiB 数组，
        //   池子在 GC 时把闲置大数组修剪掉，隔十几秒的下一次又重新分配。改成原生内存后每次写不进 GC 堆。
        // 判据：真 LibHac 服务端 + 主机文件 + 苹果事务原语（同真机），账号存档写 1.29 MB 共 4 次（含第一次、含强制完整 GC 之后那次），
        //   每次写入本线程托管分配 < 4096 B（剩下的是 LibHac 句柄 / 结果这类小对象，实测 88 B）。旧实现第一次写 2097424 B（负对照）。
        //   SD 卡（不走事务层）同样写 4 次作对照：0 B。
        [SoloTest("--save-write-alloc")]
        internal static int SaveWriteAlloc()
        {
            string root = Path.Combine(Path.GetTempPath(), $"s2a-save-alloc-{Guid.NewGuid():N}");
            var prev = S2AHostFileSystem.Transaction;
            int bad = 0;
            try
            {
                Directory.CreateDirectory(root);
                AppDataManager.Initialize(root);
                if (AppDataManager.BaseDirPath != root) throw new InvalidOperationException("测试数据根目录未生效");
                S2AHostFileSystem.Transaction = new S2A.Apple.SaveCommit.AppleHostDirectoryTransaction();
                using VirtualFileSystem vfs = VirtualFileSystem.CreateInstance();
                using LibHacHorizonManager horizon = new();
                horizon.InitializeFsServer(vfs);
                horizon.InitializeArpServer();
                horizon.InitializeBcatServer();
                horizon.InitializeSystemClients();
                var fs = horizon.RyujinxClient.Fs;
                const int Size = 1352000, Limit = 4096;
                byte[] data = new byte[Size]; new Random(1).NextBytes(data);
                var app = new LibHac.Ncm.ApplicationId(0x0100000000ABC000);
                var user = new UserId(1, 2);
                fs.CreateSaveData(app, user, app.Value, 16 << 20, 16 << 20, SaveDataFlags.None).ThrowIfFailure();
                fs.MountSaveData("s2asv"u8, app, user).ThrowIfFailure();
                fs.MountSdCard("s2asd"u8).ThrowIfFailure();
                foreach (var (mount, path, txn) in new[] { ("s2asv", "s2asv:/big.bin", true), ("s2asd", "s2asd:/big.bin", false) })
                {
                    byte[] p = Encoding.ASCII.GetBytes(path + "\0");
                    fs.CreateFile(p, Size).ThrowIfFailure();
                    for (int i = 0; i < 4; i++)
                    {
                        if (i == 3) { GC.Collect(2, GCCollectionMode.Forced, true, true); GC.WaitForPendingFinalizers(); }
                        fs.OpenFile(out FileHandle h, p, OpenMode.ReadWrite).ThrowIfFailure();
                        long a0 = GC.GetAllocatedBytesForCurrentThread();
                        fs.WriteFile(h, 0, data, WriteOption.None).ThrowIfFailure();
                        long w = GC.GetAllocatedBytesForCurrentThread() - a0;
                        fs.FlushFile(h).ThrowIfFailure(); fs.CloseFile(h);
                        if (txn) fs.Commit(Encoding.ASCII.GetBytes(mount)).ThrowIfFailure();
                        bool ok = txn ? w < Limit : w == 0;
                        bad += ok ? 0 : 1;
                        Console.WriteLine($"{(ok ? "通" : "不通")} {path}{(txn ? "（事务层）" : "（对照，不走事务层）")} 第 {i + 1} 次{(i == 3 ? "（强制完整 GC 之后）" : "")}写 {Size} B：" +
                            $"期望托管分配 {(txn ? $"< {Limit}" : "0")} B → 实得 {w} B");
                    }
                }
                byte[] back = new byte[Size];
                fs.OpenFile(out FileHandle r, "s2asv:/big.bin\0"u8, OpenMode.Read).ThrowIfFailure();
                fs.ReadFile(out long got, r, 0, back).ThrowIfFailure();
                fs.CloseFile(r);
                bool same = got == Size && back.AsSpan().SequenceEqual(data);
                bad += same ? 0 : 1;
                Console.WriteLine($"{(same ? "通" : "不通")} 存档读回：期望 {Size} B 与写入逐字节相同 → 实得 {got} B、{(same ? "相同" : "不同")}");
                fs.Unmount("s2asv"u8); fs.Unmount("s2asd"u8);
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
