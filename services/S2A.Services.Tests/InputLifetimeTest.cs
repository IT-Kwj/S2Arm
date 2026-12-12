using System;
using System.Threading;

namespace S2A.Services.Tests
{
    public static unsafe partial class Program
    {
        private static void InputLifetimeTest(bool selfOnly = false)
        {
            int calls = 0;
            using var called = new ManualResetEventSlim(false);
            InputPump.TouchHook = _ => { Interlocked.Increment(ref calls); called.Set(); };
            try
            {
                if (!selfOnly)
                {
                InputPump.Start(Host.Device);
                bool first = called.Wait(2000);
                InputPump.Stop();
                int before = Volatile.Read(ref calls);
                called.Reset();
                InputPump.Start(Host.Device);
                bool second = called.Wait(2000) && Volatile.Read(ref calls) > before;
                InputPump.Stop();
                Check("输入泵停止后重启：两次均收到真实采样回调", "True / True", $"{first} / {second}");
                }

                bool rejected = false;
                called.Reset();
                InputPump.TouchHook = _ =>
                {
                    try { InputPump.Stop(); }
                    catch (InvalidOperationException) { rejected = true; }
                    called.Set();
                };
                InputPump.Start(Host.Device);
                bool entered = called.Wait(2000);
                InputPump.Stop();
                Check("输入泵采样回调内不能自停后释放会话", "True / True", $"{entered} / {rejected}");

                // 停泵之后迟到的声明回调（12-12）：服务线程在 Stop 摘回调前已读到委托（这里 follow 就是读到的那份），Stop 持 _followSync 复位期间
                //   它进 FollowNow 卡在这把锁上，复位完放行。不得另起采样泵、不得改已拆掉的手柄。确定性：钩子在 Stop 持锁时起服务线程，
                //   等它真的阻塞在锁上（线程状态 WaitSleepJoin）再让 Stop 往下复位；游戏只声明 Player1（不含掌机格），跟随会走到 SetPrimary
                var npads = Host.Device.Hid.Npads;
                npads.ClearSupportedPlayers(); npads.SetSupportedPlayer(Ryujinx.HLE.HOS.Services.Hid.PlayerIndex.Player1);
                InputPump.TouchHook = null;
                InputPump.Start(Host.Device);
                Action<Ryujinx.HLE.Switch> follow = Ryujinx.HLE.HOS.Services.Hid.NpadDevices.S2ASupportedChanged;
                Thread late = null; bool blocked = false;
                InputPump.TestStopLockedHook = () =>
                {
                    late = new Thread(() => follow(Host.Device)) { IsBackground = true };
                    late.Start();
                    var sw = System.Diagnostics.Stopwatch.StartNew();
                    while (!(blocked = (late.ThreadState & ThreadState.WaitSleepJoin) != 0) && sw.ElapsedMilliseconds < 10_000) Thread.Yield();
                };
                InputPump.Stop();
                InputPump.TestStopLockedHook = null;
                bool done = late != null && late.Join(10_000);
                bool zombie = InputPump.PumpRunning;
                string player = InputPump.Player.ToString();
                for (int i = 0; i < 9; i++) npads.SetSupportedPlayer((Ryujinx.HLE.HOS.Services.Hid.PlayerIndex)i);   // 还原成 Player1–8 + 掌机格都收
                Check("输入泵停止后迟到的声明回调：服务线程卡在锁上、复位后放行，不另起采样泵、主手柄不被改",
                      "True / True / False / Handheld", $"{blocked} / {done} / {zombie} / {player}");
            }
            finally
            {
                InputPump.Stop();
                InputPump.TouchHook = null;
            }
        }
    }
}
