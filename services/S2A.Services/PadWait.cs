using System;
using System.Runtime.InteropServices;
using System.Threading;

namespace S2A.Services;

// #3180（D-BYWD）：多人局里一只实体手柄断开（关机 / 蓝牙掉线），游戏拉起手柄设置小程序要回原人数。真机上小程序停在「连接手柄」界面，
//   等玩家接回，或点「取消」让游戏退回上一步（真机人数不够下限只能取消）；原先自动应答立即答「已配好」，小程序重验仍缺人、游戏立即重开（3 分钟 1723 次，画面停住）。
//   这里照真机在小程序线程上等：
//   - 不占输入线程：接回由 InputPump 采样到在线位图变化时 Signal 唤醒；
//   - 不占前端主线程：前端每秒轮询 S2A_PadWaitState 出提示（runtime/src/direct_prompt.c s2a_pad_wait_poll），
//     玩家点「取消」调 S2A_PadWaitCancel；
//   - 收局（InputPump.Stop）也唤醒；没有超时轮询：不接不点就一直睡，不耗 CPU。
public static unsafe class PadWait
{
    private static readonly object Sync = new();
    private static int _need, _have, _generation, _seq;
    private static bool _cancel;
    internal static int Wakeups;   // 单测：等待期间被唤醒的次数（不接回、不点、不收局 = 0）

    // 等到 have() ≥ need 回 true；玩家取消或 stopping() 为真回 false。在调用线程上睡，等的过程中 State 报 need / have
    internal static bool Wait(int need, Func<int> have, Func<bool> stopping)
    {
        lock (Sync)
        {
            _generation = ++_seq; _need = need; _cancel = false;
            try
            {
                while (true)
                {
                    _have = have();
                    if (_have >= need) return true;
                    if (_cancel || stopping()) return false;
                    Monitor.Wait(Sync);
                    Wakeups++;
                }
            }
            finally { _generation = 0; _need = _have = 0; _cancel = false; }
        }
    }

    internal static void Signal() { lock (Sync) Monitor.PulseAll(Sync); }

    // 正在等返回这次等待的代号（> 0），need / have = 游戏要几只、现在连着几只；没在等返回 0
    internal static int State(out int need, out int have) { lock (Sync) { need = _need; have = _have; return _generation; } }

    // 玩家在提示里选「取消」：只取消给出的这一次等待（提示晚到、已换下一次等待时不误取消）
    internal static void Cancel(int generation)
    {
        lock (Sync)
        {
            if (generation == 0 || generation != _generation) return;
            _cancel = true;
            Monitor.PulseAll(Sync);
        }
    }

    /// C 侧声明：int S2A_PadWaitState(int *need, int *have)；任意线程随时可调、不阻塞（只拿一把短锁）、不分配
    [UnmanagedCallersOnly(EntryPoint = "S2A_PadWaitState")]
    public static int ExportState(int* need, int* have)
    {
        int generation = State(out int n, out int h);
        if (need != null) *need = n;
        if (have != null) *have = h;
        return generation;
    }

    /// C 侧声明：void S2A_PadWaitCancel(int generation)
    [UnmanagedCallersOnly(EntryPoint = "S2A_PadWaitCancel")]
    public static void ExportCancel(int generation) => Cancel(generation);
}
