// 出安卓包「翻译成 Vulkan」逐键进度的写端（#2816）。本文件不进 Vulkan 侧指纹 VkFp（VkFp.targets 的 Exclude）：
//   它只往 S2A_PROGRESS 写「时刻\t阶段\t已完成\t总数」，不碰任何翻译产物；改进度写法不该让安卓玩家整库重译。
//   t_dsh_vklib.sh ⑦ 核：改本文件 → 指纹不变。别往这里放任何影响产物的代码。
using System;
using System.IO;
using System.Text;

namespace S2A.DshVkLib
{
    /// <summary>出包进度协议的写端（格式同 tools/progress.py 与 dsh_batch 的 Ticker：时刻\t阶段\t已完成\t总数；S2A_PROGRESS 没给就不写；
    /// 1 秒限频、首行 0 与最后一项必写）。追加时允许别的写者同时开着（Windows 共享锁，#2034 同因），写不进重试两次后丢这一行，不让出库失败</summary>
    sealed class VkProgress
    {
        readonly string stage, path; readonly int total; int done; long last;
        public VkProgress(string stage, int total) { this.stage = stage; this.total = Math.Max(total, 0); path = Environment.GetEnvironmentVariable("S2A_PROGRESS"); Write(0, true); }
        public void Step() { int d = System.Threading.Interlocked.Increment(ref done); Write(d, d >= total); }
        void Write(int d, bool force)
        {
            if (string.IsNullOrEmpty(path) || total == 0) return;
            long now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            lock (this)
            {
                if (!force && now - last < 1) return;
                last = now;
                var bytes = Encoding.UTF8.GetBytes($"{now}\t{stage}\t{Math.Min(d, total)}\t{total}\n");
                for (int i = 0; i < 3; i++)
                    try { ProgressAppend.Line(path, bytes); return; }   // 跨进程原子追加（dsh/batch/ProgressAppend.cs）
                    catch (IOException) { if (i < 2) System.Threading.Thread.Sleep(20); }
                    catch (UnauthorizedAccessException) { return; }
            }
        }
    }
}
