using System;
using System.IO;
using Ryujinx.HLE.HOS;
using Ryujinx.HLE.HOS.Services.Am.AppletOE.ApplicationProxyService.ApplicationProxy.Types;

namespace S2A.Services.Tests
{
    // 用户通道交接（ChannelHandoff.cs）：换进程重新起局的壳（安卓）在换程序 / 同程序重启前写下一局的通道，新进程读回。
    //   期望按 Ryujinx 真值手写（UserChannelPersistence.ExecuteProgram：PreviousIndex = 旧 Index、Index = value / RestartProgram 不变、
    //   ShouldRestart 真；Unpop 的数据按栈序 Pop）：
    //   ① 存 / 读一个来回：上一序号 0、序号 2、方式 ExecuteProgram、ShouldRestart 真，栈顶先出（先 b 后 a），读完文件删掉
    //   ② 壳给了路径：同程序重启受理 → 文件在、读回序号 0 / 上一序号 0；重启不受理（-3）→ 文件删掉、内存里的通道不动
    //   ③ 没给路径（苹果）：不写文件；读不存在的文件回 false、通道不动
    //   ④ 坏文件（魔数错 / 序号越界 / 尾部多字节 / 截断）抛 InvalidDataException，不悄悄从序号 0 起
    public static unsafe partial class Program
    {
        [SoloTest("--channel-handoff")]
        private static int ChannelHandoffTest()
        {
            string root = Path.Combine(Path.GetTempPath(), $"s2a_channel_handoff_{Environment.ProcessId}");
            Directory.CreateDirectory(root);
            string path = Path.Combine(root, "channel_handoff.bin");
            bool ok = true;
            void Row(string what, string want, string got)
            {
                bool pass = want == got; ok &= pass;
                Console.WriteLine($"{what}：期望 {want} → 真结果 {got} {(pass ? "✓" : "✗")}");
            }
            static string Bytes(byte[] b) => b == null ? "null" : Convert.ToHexString(b);
            try
            {
                // ① 来回
                var before = new UserChannelPersistence();
                before.Push(new byte[] { 0xA1 });
                before.Push(new byte[] { 0xB2, 0xB3 });
                ChannelHandoff.Save(path, before, ProgramSpecifyKind.ExecuteProgram, 2);
                Row("① 存完内存里的通道不动（上一序号 / 序号 / 栈）", "-1 / 0 / 非空", $"{before.PreviousIndex} / {before.Index} / {(before.IsEmpty ? "空" : "非空")}");
                var after = new UserChannelPersistence();
                bool loaded = ChannelHandoff.Load(path, after);
                Row("① 读回：上一序号 / 序号 / 方式 / ShouldRestart", "0 / 2 / ExecuteProgram / True",
                    $"{after.PreviousIndex} / {after.Index} / {after.Kind} / {after.ShouldRestart}");
                Row("① 读回的栈：先出 / 再出 / 再出", "B2B3 / A1 / null", $"{Bytes(after.Pop())} / {Bytes(after.Pop())} / {Bytes(after.Pop())}");
                Row("① Load 回值 / 读完文件还在", "True / False", $"{loaded} / {File.Exists(path)}");

                // ② 壳给了路径：走 HostUi.ExecuteProgram 真路径
                Environment.SetEnvironmentVariable(ChannelHandoff.Variable, path);
                int restartRc = 0, restarts = 0;
                Host.RestartHook = () => { restarts++; return restartRc; };
                var ui = new HostUi();
                Host.Channel.Push(new byte[] { 0xC4 });
                ui.ExecuteProgram(null, ProgramSpecifyKind.RestartProgram, 0);
                Row("② 同程序重启受理：重启调用 / 交接文件在", "1 / True", $"{restarts} / {File.Exists(path)}");
                var next = new UserChannelPersistence();
                ChannelHandoff.Load(path, next);
                Row("② 下一局通道：上一序号 / 序号 / 方式 / 栈顶", "0 / 0 / RestartProgram / C4",
                    $"{next.PreviousIndex} / {next.Index} / {next.Kind} / {Bytes(next.Pop())}");

                restartRc = -3;
                long red0 = Red.Total;
                ui.ExecuteProgram(null, ProgramSpecifyKind.ExecuteProgram, 0);
                Row("② 重启不受理（-3）：报红 / 交接文件在", "+1 / False", $"+{Red.Total - red0} / {File.Exists(path)}");

                // ③ 没给路径
                Environment.SetEnvironmentVariable(ChannelHandoff.Variable, null);
                restartRc = 0;
                ui.ExecuteProgram(null, ProgramSpecifyKind.RestartProgram, 0);
                Row("③ 没给路径：路径 / 交接文件在", "null / False", $"{ChannelHandoff.PathFromEnvironment() ?? "null"} / {File.Exists(path)}");
                var untouched = new UserChannelPersistence();
                Row("③ 读不存在的文件：回值 / 序号", "False / 0", $"{ChannelHandoff.Load(path, untouched)} / {untouched.Index}");

                // ④ 坏文件
                string Bad(byte[] raw)
                {
                    File.WriteAllBytes(path, raw);
                    try { ChannelHandoff.Load(path, new UserChannelPersistence()); return "没抛"; }
                    catch (InvalidDataException) { return "InvalidData"; }
                    catch (EndOfStreamException) { return "截断"; }
                }
                ChannelHandoff.Save(path, before, ProgramSpecifyKind.ExecuteProgram, 1);
                byte[] good = File.ReadAllBytes(path);
                byte[] magic = (byte[])good.Clone(); magic[0] ^= 1;
                byte[] range = (byte[])good.Clone(); BitConverter.GetBytes(16).CopyTo(range, 8);   // 序号字段 = 16（上限 15）
                byte[] tail = new byte[good.Length + 1]; good.CopyTo(tail, 0);
                byte[] cut = good[..^1], head = good[..10];   // 少 1 字节截在数据里；只剩 10 字节截在头里
                Row("④ 魔数错 / 序号 16 / 尾部多 1 字节 / 少 1 字节 / 截在头里", "InvalidData / InvalidData / InvalidData / InvalidData / InvalidData",
                    $"{Bad(magic)} / {Bad(range)} / {Bad(tail)} / {Bad(cut)} / {Bad(head)}");
            }
            finally
            {
                Host.RestartHook = null;
                Environment.SetEnvironmentVariable(ChannelHandoff.Variable, null);
                Directory.Delete(root, true);
            }
            Console.WriteLine(ok ? "通道交接：全部符合" : "通道交接：有不符");
            return ok ? 0 : 1;
        }
    }
}
