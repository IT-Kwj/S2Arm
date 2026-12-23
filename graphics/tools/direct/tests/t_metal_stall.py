#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""Metal 单次编译按「真无进展」停（12-09 #2875）：dsh/batch/Stall.cs 原样 + Build.cs 里的 Spawn 类原样编进一个小程序。
期望手写，不照实现反推：
  ① 判定（Stall.Watch，无进展限时 10 秒、兜底 60 秒，每 5 秒一个读数）：
     CPU 一直在涨 → 55 秒不停、60 秒按兜底停（hard）；CPU 涨到 20 秒后不动 → 25 秒不停、30 秒停（idle）；
     CPU 不动但输出在涨 → 不停；CPU 读不到（-1）、输出不动 → 10 秒停
  ② 真进程（macOS，posix_spawn 自成进程组，无进展限时 2 秒、每 5 秒看一次）：
     一直在算的子进程跑 9 秒 → 不被停、退出码 0（原先墙钟 2 秒就杀）；一直睡的子进程 → 被停，原因 idle，用时 < 30 秒
  ③ MacGroupCpu：忙进程组 1 秒前后读数变了；睡眠进程组读数不变
需要预装 .NET 10 SDK（DOTNET 或 PATH 里的 dotnet）；②③ 只在 macOS 跑。"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[4]
batch = ROOT / 'graphics/tools/direct/dsh/batch'
build = (batch / 'Build.cs').read_text(encoding='utf-8')
head = '/// <summary>macOS 上不 fork 起子进程'
start = build.index(head)
brace = build.index('{', build.index('static unsafe class Spawn', start))
depth = 0
for pos in range(brace, len(build)):
    depth += (build[pos] == '{') - (build[pos] == '}')
    if depth == 0:
        end = pos + 1
        break
spawn = build[start:end]
dotnet = os.environ.get('DOTNET') or shutil.which('dotnet') or str(Path.home() / '.dotnet/dotnet')
if not Path(dotnet).exists() and not shutil.which(dotnet):
    sys.exit('需要预先安装 .NET 10 SDK（DOTNET）；本测试不下载工具。')

HARNESS = r'''
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
__SPAWN__
static class TestProgram {
    static int failures;
    static void Check(bool ok, string label) { Console.WriteLine((ok ? "PASS " : "FAIL ") + label); if (!ok) failures++; }
    static List<(double T, bool Dead)> Run(Func<double, long> cpu, Func<double, long> outB) {
        var w = new Stall.Watch(0, 10, 60); var r = new List<(double, bool)>();
        for (double t = 5; t <= 70; t += 5) { bool d = w.Dead(t, cpu(t), outB(t)); r.Add((t, d)); if (d) break; }
        return r;
    }
    static double FirstDead(List<(double T, bool Dead)> r) { foreach (var x in r) if (x.Dead) return x.T; return -1; }
    public static int Main(string[] args) {
        Check(FirstDead(Run(t => (long)t * 100, t => 0)) == 60, "busy all along: not stopped before 60 s, stopped by the hard cap at 60 s");
        var w = new Stall.Watch(0, 10, 60); for (double t = 5; t <= 55; t += 5) w.Dead(t, (long)t, 0); w.Dead(60, 60, 0);
        Check(w.Why == "hard", "hard cap reason = hard");
        Check(FirstDead(Run(t => (long)Math.Min(t, 20) * 100, t => 0)) == 30, "CPU flat after 20 s: still alive at 25 s, stopped at 30 s");
        Check(FirstDead(Run(t => 7, t => (long)t)) == 60, "CPU flat but output growing: not stopped (only the hard cap)");
        Check(FirstDead(Run(t => -1, t => 0)) == 10, "no CPU reading and no output: stopped at 10 s");
        if (!OperatingSystem.IsMacOS()) return failures == 0 ? 0 : 1;
        var py = args[0];
        var sw = Stopwatch.StartNew();
        var (rc1, _, why1) = Spawn.Run(new[] { py, "-c", "import time\nt=time.monotonic()\nwhile time.monotonic()-t<9: pass" }, 2);
        Check(why1 == null && rc1 == 0 && sw.Elapsed.TotalSeconds >= 8.5, $"busy child for 9 s with a 2 s no-progress limit: not stopped (rc {rc1}, why {why1}, {sw.Elapsed.TotalSeconds:F1} s)");
        sw.Restart();
        var (rc2, _, why2) = Spawn.Run(new[] { py, "-c", "import time; time.sleep(60)" }, 2);
        Check(why2 == "idle" && sw.Elapsed.TotalSeconds < 30, $"sleeping child: stopped as idle (rc {rc2}, why {why2}, {sw.Elapsed.TotalSeconds:F1} s)");
        foreach (var (code, moves) in new[] { ("import os,time\nos.setpgid(0,0)\nt=time.monotonic()\nwhile time.monotonic()-t<4: pass", true), ("import os,time\nos.setpgid(0,0)\ntime.sleep(4)", false) }) {
            var p = Process.Start(py, new[] { "-c", code }); Thread.Sleep(800);
            long a = Stall.MacGroupCpu(p.Id); Thread.Sleep(1000); long b = Stall.MacGroupCpu(p.Id);
            Check(a >= 0 && b >= 0 && (a != b) == moves, $"MacGroupCpu {(moves ? "busy group changes" : "sleeping group stays")} ({a} → {b})");
            p.Kill(); p.WaitForExit();
        }
        return failures == 0 ? 0 : 1;
    }
}
'''

with tempfile.TemporaryDirectory(prefix='metal-stall-test-') as d:
    root = Path(d)
    (root / 'Program.cs').write_text(HARNESS.replace('__SPAWN__', spawn), encoding='utf-8')
    shutil.copy(batch / 'Stall.cs', root / 'Stall.cs')
    (root / 'test.csproj').write_text('<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup>'
        '<OutputType>Exe</OutputType><TargetFramework>net10.0</TargetFramework><AllowUnsafeBlocks>true</AllowUnsafeBlocks>'
        '<Nullable>disable</Nullable></PropertyGroup></Project>')
    config = root / 'NuGet.Config'
    config.write_text('<configuration><packageSources><clear /></packageSources></configuration>')
    env = dict(os.environ, DOTNET_CLI_HOME=str(root / 'dotnet-home'), DOTNET_CLI_TELEMETRY_OPTOUT='1',
               DOTNET_SKIP_FIRST_TIME_EXPERIENCE='1')
    for command in [[dotnet, 'restore', str(root / 'test.csproj'), '--configfile', str(config), '-v', 'q'],
                    [dotnet, 'build', str(root / 'test.csproj'), '--no-restore', '-v', 'q',
                     '-p:UseSharedCompilation=false', '-nodeReuse:false']]:
        result = subprocess.run(command, env=env, capture_output=True, text=True)
        if result.returncode:
            print(result.stdout + result.stderr)
            sys.exit(result.returncode)
    sys.exit(subprocess.run([dotnet, str(root / 'bin/Debug/net10.0/test.dll'), sys.executable], env=env).returncode)
