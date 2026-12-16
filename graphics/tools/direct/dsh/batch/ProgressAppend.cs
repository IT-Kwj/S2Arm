// 出包进度文件（S2A_PROGRESS，tools/progress.py 协议）的跨进程原子追加：dsh_batch 的 Ticker、Vulkan 库出包的 VkProgress、解包的进度行都走这里
//   （vklib / nx_unpack 的工程按链接编进同一份源码），单测 tests/progress_append_test.sh。
// 12-16：.NET 的 FileMode.Append 在 macOS / Linux 上不带 O_APPEND，只在打开时定位到文件尾一次；进度文件同时有几个进程在写
//   （dsh_batch 主进程与接力计数的 --c1cb --tick 子进程、作业层 Python），同时追加会写到同一偏移、互相覆盖：丢行，还留下没有制表符的半行，
//   读端按列拆就抛异常（门禁 dmsh_reuse 收尾遍进度时红时绿）。3 进程各追加 2 万行：Mac 44436 / 60000 行、坏 48；Linux 49637 / 60000、坏 796。
// Unix 走 libc 两参数 open(O_WRONLY|O_APPEND) + 一次 write：内核每次写都追加到当时的文件尾。不用三参数 open(path, flags, mode)：
//   mode 是可变参数，macOS arm64 走栈传，按普通参数传进去是垃圾值（新建文件权限乱、之后打不开、追加全丢）；文件还没有就先用 FileStream 建空的再开。
// Windows 照旧走 FileStream 追加（作业层 Python 同时开着它，不能独占）。
using System;
using System.IO;
using System.Runtime.InteropServices;

static class ProgressAppend
{
    [DllImport("libc", EntryPoint = "open", SetLastError = true)] static extern int Open(string path, int flags);   // 平台例外：Unix 原子追加
    [DllImport("libc", EntryPoint = "write", SetLastError = true)] static extern nint Write(int fd, byte[] buf, nint count);   // 平台例外：Unix 原子追加
    [DllImport("libc", EntryPoint = "close")] static extern int Close(int fd);   // 平台例外：Unix 原子追加

    /// <summary>把 bytes（一行或几行，整段）一次追加到 path 末尾；写不进抛 IOException（调用方决定丢这一行还是重试）</summary>
    internal static void Line(string path, byte[] bytes)
    {
        if (OperatingSystem.IsWindows())   // 平台例外：Windows 没有 O_APPEND
        {
            using var f = new FileStream(path, FileMode.Append, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete);
            f.Write(bytes, 0, bytes.Length); return;
        }
        int flags = 1 | (OperatingSystem.IsMacOS() ? 0x8 : 0x400);   // 平台例外：O_WRONLY 1；O_APPEND macOS 0x8、Linux 0x400
        int fd = Open(path, flags);
        if (fd < 0) { new FileStream(path, FileMode.OpenOrCreate, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete).Dispose(); fd = Open(path, flags); }
        if (fd < 0) throw new IOException($"open {path}: errno {Marshal.GetLastPInvokeError()}");
        try { if (Write(fd, bytes, bytes.Length) != bytes.Length) throw new IOException($"write {path}: errno {Marshal.GetLastPInvokeError()}"); }
        finally { Close(fd); }
    }
}
