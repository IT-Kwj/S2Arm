// 出包进度文件跨进程追加（tests/progress_append_test.sh）：起 3 个本程序的子进程，同时往一个还不存在的文件各追加 2 万行，
//   核行数、每行恰好出现一次、没有半行、新建文件的权限。期望值不经被测实现：3 × 20000 = 60000 行，每行内容按（写者号, 序号）确定，权限 = 0666 & ~umask
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;

static class Program
{
    const int Writers = 3, Lines = 20000;
    static string Row(int w, int i) => w == 1 ? $"#dsh_activity\t{{\"w\":{w},\"i\":{i}}}\n" : $"1797400000\t直连库·两张表收尾·{w}\t{i}\t{Lines}\n";

    static int Main(string[] args)
    {
        if (args.Length == 3 && args[0] == "write")
        {
            int w = int.Parse(args[2]);
            for (int i = 0; i < Lines; i++) ProgressAppend.Line(args[1], Encoding.UTF8.GetBytes(Row(w, i)));
            return 0;
        }
        if (args.Length == 1 && args[0] == "flags")   // ④ 标志表（期望手写自 <fcntl.h>：O_WRONLY 1；O_APPEND Darwin 0x8、Linux 0x400；Darwin 的 0x400 是 O_TRUNC）
        {
            bool okf = ProgressAppend.AppendFlags(false) == 0x9 && ProgressAppend.AppendFlags(true) == 0x401;
            Console.WriteLine($"{(okf ? "PASS" : "FAIL")} append flags: darwin {ProgressAppend.AppendFlags(false):x} (want 9), linux {ProgressAppend.AppendFlags(true):x} (want 401)");
            return okf ? 0 : 1;
        }
        string dir = args[0], path = Path.Combine(dir, "progress.tsv");
        int umask = Convert.ToInt32(args[1], 8);
        // 本进程若由 dotnet 宿主起（dotnet Probe.dll），子进程要带上 dll；由 apphost 起（dotnet run 缺省）则直接起自己
        string host = Environment.ProcessPath, pre = Path.GetFileNameWithoutExtension(host) == "dotnet" ? $"\"{typeof(Program).Assembly.Location}\" " : "";
        var kids = Enumerable.Range(0, Writers).Select(w => Process.Start(new ProcessStartInfo(host, $"{pre}write \"{path}\" {w}") { UseShellExecute = false })).ToList();
        foreach (var k in kids) k.WaitForExit();
        int bad = 0;
        var want = new HashSet<string>(Enumerable.Range(0, Writers).SelectMany(w => Enumerable.Range(0, Lines).Select(i => Row(w, i).TrimEnd('\n'))));
        var got = File.Exists(path) ? File.ReadAllText(path, Encoding.UTF8).Split('\n').Where(l => l.Length > 0).ToList() : new List<string>();
        var seen = new HashSet<string>();
        foreach (var l in got) if (!want.Contains(l) || !seen.Add(l)) bad++;
        int mode = File.Exists(path) ? (int)File.GetUnixFileMode(path) : -1, wantMode = 0x1B6 & ~umask;   // 0666 & ~umask
        bool ok = kids.All(k => k.ExitCode == 0) && got.Count == Writers * Lines && seen.Count == Writers * Lines && bad == 0 && mode == wantMode;
        Console.WriteLine($"{(ok ? "PASS" : "FAIL")} progress append: {got.Count} lines (want {Writers * Lines}), distinct {seen.Count}, bad {bad} (want 0), "
            + $"mode {(mode < 0 ? "none" : Convert.ToString(mode, 8))} (want {Convert.ToString(wantMode, 8)}), writer exits {string.Join(",", kids.Select(k => k.ExitCode))}");
        return ok ? 0 : 1;
    }
}
