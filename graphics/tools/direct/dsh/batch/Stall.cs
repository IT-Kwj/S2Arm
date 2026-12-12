// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 编译子进程「真无进展」判定（12-09 #2875）：原先 metal / metallib 单次编译按墙钟限时（180 秒起），
//   空载机器上最重的那支 metallib 本身就要 180 秒以上，在编、CPU 一直在涨也被停掉；多款同时出时排队慢的也被判超时，整款失败。
//   改为：每 PollS 秒看一次编译器整组进程的 CPU 时间与它写出的输出字节，任一在涨就算有进展；连续 idleS 秒都没涨才判卡死、停掉。
//   HardS 是兜底上限（编译器自己死循环时 CPU 一直在涨，不能永远等）：远大于正常最重一支的用时。
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

static class Stall
{
    public const int PollS = 5;
    /// <summary>兜底上限：至少 1 小时、且不少于无进展限时的 10 倍</summary>
    public static int HardS(int idleS) => Math.Max(3600, idleS * 10);

    /// <summary>一次编译的看守：Dead(此刻秒数, 进程树 CPU 读数, 输出字节) → 该不该停。读数只比较变没变（单位随平台），读不到给 -1（算没变）</summary>
    public sealed class Watch
    {
        // 起点读数按 0：编译器整组是这次新起的，起步时 CPU 时间、输出都是 0——第一个读数比 0 大就算有进展
        readonly int idleS, hardS; readonly double start; double last; long cpu, outB;
        public Watch(double now, int idleS, int hardS) { this.idleS = idleS; this.hardS = hardS; start = last = now; }
        /// <summary>停掉的原因（Dead 回 true 之后）：idle = 无进展；hard = 到兜底上限</summary>
        public string Why { get; private set; }
        public bool Dead(double now, long cpuReading, long outBytes)
        {
            lock (this)
            {
                bool moved = (cpuReading >= 0 && cpuReading != cpu) || outBytes != outB;
                if (cpuReading >= 0) cpu = cpuReading;
                outB = outBytes;
                if (moved) last = now;
                if (now - start >= hardS) { Why = "hard"; return true; }
                if (now - last >= idleS) { Why = "idle"; return true; }
                return false;
            }
        }
    }

    /// <summary>读完编译器的 stderr，边读边把读到的字符数记进 n[0]（看守按它判输出在不在涨）</summary>
    public static string ReadCounting(TextReader r, long[] n)
    {
        var sb = new StringBuilder(); var buf = new char[4096]; int k;
        while ((k = r.Read(buf, 0, buf.Length)) > 0) { sb.Append(buf, 0, k); Interlocked.Add(ref n[0], k); }
        return sb.ToString();
    }

    // ---- 整组进程的 CPU 读数 ----
    [DllImport("libc")] static extern int proc_listpids(uint type, uint typeinfo, int[] buffer, int buffersize);   // 平台例外：macOS libproc
    [DllImport("libc")] static extern int proc_pid_rusage(int pid, int flavor, byte[] buffer);   // 平台例外：macOS libproc
    const uint PROC_PGRP_ONLY = 2;
    /// <summary>macOS：进程组 pgid 里还活着的各进程 CPU 时间（用户 + 内核，mach 时间单位）之和 + 进程个数的组合读数；读不到 → -1。
    /// 组里有进程退出时和会变小：照样算「变了」（有进程结束本身就是进展）</summary>
    public static long MacGroupCpu(int pgid)
    {
        if (!OperatingSystem.IsMacOS()) return -1;   // 平台例外：macOS libproc
        try
        {
            var pids = new int[4096];
            int n = proc_listpids(PROC_PGRP_ONLY, (uint)pgid, pids, pids.Length * 4) / 4;
            if (n <= 0) return -1;
            long sum = 0; var ri = new byte[96];   // rusage_info_v0：uuid[16] 之后 user_time、system_time 各 8 字节
            for (int i = 0; i < n; i++)
                if (pids[i] > 0 && proc_pid_rusage(pids[i], 0, ri) == 0) sum += BitConverter.ToInt64(ri, 16) + BitConverter.ToInt64(ri, 24);
            return sum * 64 + n;
        }
        catch (Exception e) when (e is DllNotFoundException or EntryPointNotFoundException) { return -1; }
    }

    [DllImport("kernel32", SetLastError = true)] static extern bool QueryInformationJobObject(IntPtr job, int cls, long[] info, int size, IntPtr ret);   // 平台例外：Windows 作业对象
    /// <summary>Windows：作业对象里所有进程（含已退出的）累计 CPU 时间（JobObjectBasicAccountingInformation 的 TotalUserTime + TotalKernelTime，100 ns）；读不到 → -1</summary>
    public static long WinJobCpu(IntPtr job)
    {
        if (job == IntPtr.Zero || !OperatingSystem.IsWindows()) return -1;   // 平台例外：Windows 作业对象
        var info = new long[6];   // JOBOBJECT_BASIC_ACCOUNTING_INFORMATION 共 48 字节：前两项即累计用户 / 内核时间
        return QueryInformationJobObject(job, 1, info, 48, IntPtr.Zero) ? info[0] + info[1] : -1;
    }
}
