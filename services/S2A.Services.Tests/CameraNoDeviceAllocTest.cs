// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;

namespace S2A.Services.Tests
{
    // 摄像头会话（CameraNoDevice）稳态零分配：游戏一直轮询命令 29 QueryDeviceConnection（12-19 一款 Switch 2 游戏真机局每帧约 7 次，
    //   原先每次约 784 B，占整进程托管分配约 28%）。期望值按规则手写，不跑被测实现推：
    //   ① 命令 29 → 内核 0、结果 0x7c4（没检测到摄像头设备）  ② 命令 3 打开设备 → 结果 0  ③ 控制命令 3 QueryPointerBufferSize → 结果 0
    //   ④⑤ 命令 29 预热 100 次后量 1000 次，每次 0 B；消息缓冲地址按 16 对齐和差 8 各量一遍（CMIF 原始数据按地址补齐，两种布局都要走到）
    static unsafe class CameraNoDeviceAllocTest
    {
        static Dispatcher NewDispatcher() => (Dispatcher)RuntimeHelpers.GetUninitializedObject(typeof(Dispatcher));

        static string Answer(Dispatcher d, SessionTarget t, byte* buf, Msg m)
        {
            m.Write(buf);
            uint kr = t.Process(d, buf, 0x100);
            return $"0x{kr:x} / 0x{Reply.Parse(buf).Result:x}";
        }

        static (double PerCall, string Last) Steady(Dispatcher d, SessionTarget t, byte* buf)
        {
            Msg m = Msg.Cmif(29);
            for (int i = 0; i < 100; i++) { m.Write(buf); t.Process(d, buf, 0x100); }

            long total = 0;
            int calls = 0;
            uint kr = 0;

            for (int i = 0; i < 1000; i++)
            {
                m.Write(buf);
                long a0 = GC.GetAllocatedBytesForCurrentThread();
                kr = t.Process(d, buf, 0x100);
                total += GC.GetAllocatedBytesForCurrentThread() - a0;
                calls++;
            }

            return (total / (double)calls, $"{calls} 次 / 0x{kr:x} / 0x{Reply.Parse(buf).Result:x}");
        }

        [SoloTest("--camera-noalloc")]
        public static int Run()
        {
            var rows = new List<(string N, string E, string A)>();
            Dispatcher d = NewDispatcher();
            SessionTarget t = new CameraNoDevice();
            byte* raw = stackalloc byte[0x120];
            byte* a16 = (byte*)(((ulong)raw + 15) & ~15UL);
            byte* a8 = a16 + 8;

            rows.Add(("① 命令 29 QueryDeviceConnection：内核 / 结果", "0x0 / 0x7c4", Answer(d, t, a16, Msg.Cmif(29))));
            rows.Add(("② 命令 3 打开设备：内核 / 结果", "0x0 / 0x0", Answer(d, t, a16, Msg.Cmif(3))));
            rows.Add(("③ 控制命令 3 QueryPointerBufferSize：内核 / 结果", "0x0 / 0x0", Answer(d, t, a16, new Msg { Cmd = 3, Type = 5 })));

            (double b16, string last16) = Steady(d, t, a16);
            rows.Add(("④ 地址 16 对齐：命令 29 量 1000 次 / 末次内核 / 末次结果", "1000 次 / 0x0 / 0x7c4", last16));
            rows.Add(("④ 地址 16 对齐：命令 29 每次分配", "0 B", $"{b16:F0} B"));
            (double b8, string last8) = Steady(d, t, a8);
            rows.Add(("⑤ 地址差 8：命令 29 量 1000 次 / 末次内核 / 末次结果", "1000 次 / 0x0 / 0x7c4", last8));
            rows.Add(("⑤ 地址差 8：命令 29 每次分配", "0 B", $"{b8:F0} B"));

            int failures = 0;
            foreach (var (n, e, a) in rows) { bool same = e == a; if (!same) failures++; Console.WriteLine($"{(same ? "✓" : "✗")} {n}：期望 {e} → 实际 {a}"); }
            Console.WriteLine($"{(failures == 0 ? "✓" : "✗")} --camera-noalloc：{rows.Count} 项，{failures} 项不符");
            return failures == 0 ? 0 : 1;
        }
    }
}
