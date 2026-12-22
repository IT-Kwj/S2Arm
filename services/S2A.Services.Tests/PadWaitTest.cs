using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Threading;
using Ryujinx.HLE.HOS.Services.Hid;

namespace S2A.Services.Tests
{
    public static unsafe partial class Program
    {
        // #3180（D-BYWD）：多人局里断开一只实体手柄，游戏拉起手柄设置小程序要回原人数。期望按真机：小程序停在「连接手柄」等，
        //   ① 等的时候前端问得到「要 2 只、连着 1 只」，且没有接回、没有取消时不空转（等待线程 300 毫秒里 0 次醒来、占用 CPU < 30 毫秒）；
        //   ② 模拟接回（连着数变 2 + 采样泵发 Signal）→ 等待解开、回 true，前端随后问到 0（提示收起）；
        //   ③ 玩家点「取消」（按代号取消）→ 回 false；旧代号取消不影响新的一次等待；
        //   ④ 收局（stopping 变真 + Signal）→ 回 false；⑤ 本来就够数 → 不等直接 true。纯逻辑，不 boot
        [SoloTest("--pad-wait")]
        private static int PadWaitTest()
        {
            int bad = 0;
            void Row(string what, string expect, string actual)
            {
                bool ok = expect == actual; if (!ok) bad++;
                Console.WriteLine($"{(ok ? "✓" : "✗")} 等手柄接回 {what}：{expect} → {actual}");
            }
            int StateWait(int gen0, int ms)
            {
                var sw = Stopwatch.StartNew();
                while (sw.ElapsedMilliseconds < ms) { int g = PadWait.State(out _, out _); if (g != gen0) return g; Thread.Sleep(2); }
                return PadWait.State(out _, out _);
            }
            Thread Start(int need, Func<int> have, Func<bool> stopping, Action<bool> done)
            {
                var t = new Thread(() => done(PadWait.Wait(need, have, stopping))) { IsBackground = true };
                t.Start();
                return t;
            }

            // ①② 断开一只 → 等；接回 → 解开
            int live = 1; bool stop = false; bool? result = null;
            PadWait.Wakeups = 0;
            var t1 = Start(2, () => Volatile.Read(ref live), () => Volatile.Read(ref stop), r => result = r);
            int gen = StateWait(0, 2000);
            PadWait.State(out int need, out int have);
            Row("等的时候前端问到的 代号>0 / 要几只 / 连着几只", "True 2 1", $"{gen > 0} {need} {have}");
            var cpu0 = Process.GetCurrentProcess().TotalProcessorTime;   // 从进入等待后算起（不含起线程、JIT）
            Thread.Sleep(300);
            double cpuMs = (Process.GetCurrentProcess().TotalProcessorTime - cpu0).TotalMilliseconds;
            Row("没接回、没取消：300 毫秒里等待线程醒来次数", "0", PadWait.Wakeups.ToString());
            Row("没接回、没取消：300 毫秒进程占用 CPU < 30 毫秒（不空转）", "True", (cpuMs < 30).ToString());
            Row("没接回时还在等", "True", t1.IsAlive.ToString());
            PadWait.Signal();   // 采样泵别的拍（位图没够数）也可能唤醒：醒来复核仍不够，接着等
            Thread.Sleep(50);
            Row("唤醒但仍只连着 1 只 → 接着等", "True", t1.IsAlive.ToString());
            Volatile.Write(ref live, 2); PadWait.Signal();
            bool joined = t1.Join(2000);
            Row("接回 → 解开、回 true、前端随后问到 0", "True True 0", $"{joined} {result} {PadWait.State(out _, out _)}");

            // ③ 取消：旧代号不误取消，当前代号取消回 false
            live = 1; result = null;
            var t2 = Start(2, () => Volatile.Read(ref live), () => false, r => result = r);
            int gen2 = StateWait(0, 2000);
            PadWait.Cancel(gen);   // 上一次等待的代号（提示晚到）
            Thread.Sleep(50);
            Row("新一次等待代号不同、旧代号取消不生效", "True True", $"{gen2 != gen && gen2 > 0} {t2.IsAlive}");
            PadWait.Cancel(gen2);
            joined = t2.Join(2000);
            Row("点「取消」→ 解开、回 false", "True False 0", $"{joined} {result} {PadWait.State(out _, out _)}");

            // ④ 收局
            result = null; stop = false;
            var t3 = Start(2, () => 1, () => Volatile.Read(ref stop), r => result = r);
            StateWait(0, 2000);
            Volatile.Write(ref stop, true); PadWait.Signal();
            joined = t3.Join(2000);
            Row("收局 → 解开、回 false", "True False", $"{joined} {result}");

            // ⑤ 本来够数
            Row("连着数已够 → 直接 true、不留等待", "True 0", $"{PadWait.Wait(2, () => 2, () => false)} {PadWait.State(out _, out _)}");

            // ⑥ Host 何时等：宿主没登记玩家位图（-1）/ 本局没连过第二只 / 已够数都不等
            Row("小程序要 2 人、单手柄局（没连过第二只）→ 不等，照旧开镜像格", "True", HostUi.WaitForPads(2).ToString());
            return bad == 0 ? 0 : 1;
        }

        private static int s_padWaitMask;
        [UnmanagedCallersOnly] private static int PadWaitMask() => Volatile.Read(ref s_padWaitMask);

        // 端到端（经真采样泵 + 真手柄设置小程序 ControllerApplet，读游戏收到的结果 人数 / NpadId / 结果码）：宿主玩家位图 0b11（两只实体手柄）→ 0b01（断开二号）→ 游戏要 2 人：
        //   ① 小程序阻塞在等，前端问得到「要 2、连着 1」，Player2 已断开（样式 0）；② 位图回 0b11（接回）→ 采样泵唤醒，小程序回 2 人、No1(0)、Success(0)；
        //   ③ 再断开、再要 2 人，玩家点「取消」→ 小程序回 1 人、No1、Cancel(2)：真机上人数不够下限只能以取消结束（ControllerSupportResult Success = 0 / Cancel = 2），
        //   游戏据此退回上一步。修前回 Success(0)，要 2 人的游戏（多人竞速 2 人局 min=max=2）立即再拉起小程序、宿主又等，玩家出不去
        private static (int count, uint id, uint result) ShowControllerSupport2P()
        {
            var normal = new Ryujinx.HLE.HOS.Services.Am.AppletAE.AppletSession();
            var game = normal.GetConsumer();
            game.Push(new byte[0x20]);   // 公共参数（本小程序不读内容）
            var priv = new Ryujinx.HLE.HOS.Applets.ControllerSupportArgPrivate { PrivateSize = 20, ArgSize = 1072, Mode = Ryujinx.HLE.HOS.Applets.ControllerSupportMode.ShowControllerSupport,
                                                                                 NpadStyleSet = (uint)(ControllerType.ProController | ControllerType.JoyconPair), NpadJoyHoldType = 1 };
            byte[] privBytes = new byte[System.Runtime.InteropServices.Marshal.SizeOf<Ryujinx.HLE.HOS.Applets.ControllerSupportArgPrivate>()];
            System.Runtime.InteropServices.MemoryMarshal.Write(privBytes, in priv);
            game.Push(privBytes);
            byte[] arg = new byte[1072];
            arg[0] = 2; arg[1] = 2; arg[2] = 1;   // 人数下限 2、上限 2、接管连接 1（同实局日志「Arg 2 2 1 0」）
            game.Push(arg);
            new Ryujinx.HLE.HOS.Applets.ControllerApplet(Host.Device.System).Start(normal, new Ryujinx.HLE.HOS.Services.Am.AppletAE.AppletSession());
            byte[] res = game.TryPop(out byte[] r) ? r : new byte[12];
            return ((sbyte)res[0], BitConverter.ToUInt32(res, 4), BitConverter.ToUInt32(res, 8));
        }

        [SoloTest("--pad-wait-applet", Booted = true)]
        private static void PadWaitAppletTest()
        {
            uint Style(int i) => (uint)Host.Device.Hid.SharedMemory.Npads[i].InternalState.StyleSet;
            bool Settle(Func<bool> done) { for (int k = 0; k < 200 && !done(); k++) Thread.Sleep(10); return done(); }
            Host.Device.Hid.Npads.ClearSupportedPlayers();   // 游戏收 Player1–4（小程序重验只认登记过的玩家格）
            foreach (PlayerIndex p in new[] { PlayerIndex.Player1, PlayerIndex.Player2, PlayerIndex.Player3, PlayerIndex.Player4 }) Host.Device.Hid.Npads.SetSupportedPlayer(p);

            InputPump.Stop();
            InputPump.PlayerMask = &PadWaitMask;
            Volatile.Write(ref s_padWaitMask, 3);
            InputPump.SetPrimary(Host.Device, PlayerIndex.Player1, ControllerType.ProController);
            bool two = Settle(() => Style(1) == 1 && InputPump.HadSecondPhysical);
            Volatile.Write(ref s_padWaitMask, 1);
            bool dropped = Settle(() => Style(1) == 0 && InputPump.LivePhysical == 1);
            Check("应答等接回：前提 两只连着、断开二号后 Player2 断开", "True True", $"{two} {dropped}");

            (int count, uint id, uint result)? answer = null;
            var t = new Thread(() => answer = ShowControllerSupport2P()) { IsBackground = true };
            t.Start();
            Settle(() => PadWait.State(out _, out _) != 0);
            Thread.Sleep(200);
            int gen = PadWait.State(out int need, out int have);
            Check("应答等接回：断开一只后游戏要 2 人 → 小程序阻塞，前端问到 要几只 / 连着几只", "True 2 1", $"{t.IsAlive && gen > 0} {need} {have}");
            Volatile.Write(ref s_padWaitMask, 3);
            bool joined = t.Join(3000);
            Settle(() => Style(1) == 1);
            Check("应答等接回：接回（位图回 0b11）→ 游戏收到 2 人、No1、Success(0)，Player2 连上、提示收起", "True (2, 0, 0) 1 0", $"{joined} {answer} {Style(1)} {PadWait.State(out _, out _)}");

            Volatile.Write(ref s_padWaitMask, 1);
            Settle(() => Style(1) == 0 && InputPump.LivePhysical == 1);   // 同上：等 Player2 真断开再拉小程序（实机上游戏也是看到断开才拉），否则小程序先验到两格连着、不问宿主直接回 Success
            answer = null;
            t = new Thread(() => answer = ShowControllerSupport2P()) { IsBackground = true };
            t.Start();
            Settle(() => PadWait.State(out _, out _) != 0);
            PadWait.Cancel(PadWait.State(out _, out _));
            joined = t.Join(3000);
            Check("应答等接回：玩家点「取消」→ 游戏收到 1 人、No1、Cancel(2)（真机人数不够下限只能取消，游戏退回上一步）", "True (1, 0, 2)", $"{joined} {answer}");
            while (Host.Device.System.AppletState.Messages.TryDequeue(out _)) { }

            InputPump.Stop();
            InputPump.PlayerMask = null;
            InputPump.SetPrimary(Host.Device, PlayerIndex.Handheld, ControllerType.Handheld);   // 还原，不影响后面的用例
        }
    }
}
