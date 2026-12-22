using Ryujinx.HLE;
using Ryujinx.HLE.HOS.Services.Hid;
using Ryujinx.HLE.HOS.Services.Hid.Types;
using Ryujinx.HLE.HOS.Services.Hid.Types.SharedMemory.Npad;
using Ryujinx.Input;
using System;
using System.Collections.Generic;
using System.Numerics;
using System.Runtime.InteropServices;
using Stopwatch = System.Diagnostics.Stopwatch;

namespace S2A.Services
{
    // 复用 HID 泵；原始双侧双频震动不经过桌面普通双马达适配器。
    internal sealed unsafe class ControllerFeedback
    {
        [StructLayout(LayoutKind.Sequential)]
        private struct MotionSample
        {
            public ulong TimestampUs;
            public float AccelerationX, AccelerationY, AccelerationZ;
            public float GyroX, GyroY, GyroZ;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct MouseSample   // runtime/include/s2a_pad.h s2a_pad_mouse
        {
            public ulong TimestampUs;
            public short X, Y;
            public ushort Distance;
            public byte Side, Known;
        }

        private readonly NpadDevices _npads;
        private readonly delegate* unmanaged<MouseSample*, int> _readMousePair;   // 可选（Mac）：Joy-Con 2 光学鼠标，左右各一份
        private bool _mouseConnected, _mouseLogged;
        // 可选（Mac 宿主 s2a_pad_read_mouse_slot，#520）：P1 以外的玩家各自的 Joy-Con 2（游戏靠 Jcms 已连接认，两人的项目每格都查）；没导出照旧只有 P1
        private readonly delegate* unmanaged<int, MouseSample*, int> _readMouseSlot;
        private readonly List<NpadJcms.Entry> _mouseEntries = new(InputPump.MaxPads);
        private readonly delegate* unmanaged<ulong, VibrationValue*, void> _setRumblePair;
        // 按槽位震动（Mac 宿主 s2a_pad_set_rumble_slot，#520 E）：P1 以外的玩家各震各的手柄；没导出的宿主照旧只震 P1
        private readonly delegate* unmanaged<int, VibrationValue*, void> _setRumbleSlot;
        private readonly Dictionary<int, (VibrationValue Left, VibrationValue Right, long RenewAt)> _slotRumble = new();
        private readonly delegate* unmanaged<ulong, void> _stopRumble;
        private readonly delegate* unmanaged<ulong> _rumbleSession;
        private readonly delegate* unmanaged<MotionSample*, int> _readMotion;
        private readonly delegate* unmanaged<MotionSample*, int> _readMotionPair;   // 可选：左右两路（Mac Joy-Con HID）
        // 可选（Mac 宿主 s2a_pad_read_motion_slot，#520）：P1 以外的玩家各自的体感；没导出照旧只有 P1
        private readonly delegate* unmanaged<int, MotionSample*, int> _readMotionSlot;
        // 可选（Mac，补满采样）：0x30 全报告一包 3 组 IMU（相隔 5 ms）。一次取走一拍累积的全部样本，
        //   逐笔写进游戏，对齐真机 200 Hz。平台装配没登记批量源（Native.MotionBurst = 0）时照旧走单笔接口，行为不变。
        private readonly delegate* unmanaged<int, int, MotionSample*, int, int> _readMotionBurst;
        private const int MotionBurstMax = 12;
        private SixAxisInput? _burstLeft, _burstRight;   // 一对的补满采样：左 / 右上一份六轴（这一笔没新样本的那一路照带）
        private sealed class SlotMotion { public MotionInput Left, Right; public readonly GyroZeroDrift DriftLeft = new(), DriftRight = new(); public readonly float[] Orientation = new float[9], OrientationRight = new float[9]; public ulong Timestamp; public readonly List<SixAxisInput> Last = new(2); }
        private readonly Dictionary<int, SlotMotion> _slotMotion = new();
        private readonly List<SixAxisInput> _p1States = new(2);   // P1 最近一次的六轴（P1 没新样本、别人有时照样带上）
        private readonly delegate* unmanaged<int, void> _setMotionEnabled;
        private readonly List<SixAxisInput> _motionStates = new(2);
        private readonly float[] _orientation = new float[9];
        private readonly float[] _orientationRight = new float[9];
        private GyroZeroDrift _driftLeft = new(), _driftRight = new();   // P1 左 / 右（单路时只用左）；换玩家 / 会话（可能换了手柄）重学
        private MotionInput _motion, _motionRight;
        private PlayerIndex _rumblePlayer, _motionPlayer;
        private ulong _session;
        private ulong _motionSession, _motionTimestamp;
        private long _renewAt;
        private VibrationValue _left, _right;
        private bool _motionEnabled, _motionPublished, _rumbleLogged, _motionLogged, _burstLogged;
        private bool _rumblePermitted;
        private volatile bool _stopped;

        // 平台登记过（InputPump.Feedback，安卓）就用登记的地址，不再按名查主程序导出
        public static bool MotionExport(out nint motion)
        {
            motion = InputPump.Feedback.ReadMotion;
            return motion != 0 || NativeLibrary.TryGetExport(NativeLibrary.GetMainProgramHandle(), "s2a_pad_read_motion", out motion);
        }

        public ControllerFeedback(Switch device, PlayerIndex player)
        {
            _npads = device.Hid.Npads;
            _rumblePlayer = _motionPlayer = player;
            _rumblePermitted = _npads.VibrationPermitted;
            nint program = NativeLibrary.GetMainProgramHandle();
            InputPump.HostFeedback hooks = InputPump.Feedback;   // 平台登记的入口（安卓）；没登记的是 0，照旧按名查
            nint rumbleSession = hooks.RumbleSession;
            if (rumbleSession != 0 || NativeLibrary.TryGetExport(program, "s2a_pad_rumble_session", out rumbleSession))
            {
                // A feedback-capable host must export the atomic pair ABI; never silently split a game frame.
                _setRumblePair = (delegate* unmanaged<ulong, VibrationValue*, void>)(hooks.SetRumblePair != 0 ? hooks.SetRumblePair : NativeLibrary.GetExport(program, "s2a_pad_set_rumble_pair"));
                _stopRumble = (delegate* unmanaged<ulong, void>)(hooks.StopRumble != 0 ? hooks.StopRumble : NativeLibrary.GetExport(program, "s2a_pad_stop_rumble"));
                _rumbleSession = (delegate* unmanaged<ulong>)rumbleSession;
                if (NativeLibrary.TryGetExport(program, "s2a_pad_set_rumble_slot", out nint rumbleSlot))   // 平台例外：Mac / iOS 宿主（macos/front_mac.m、ios/slot_feedback.m）的可选导出
                    _setRumbleSlot = (delegate* unmanaged<int, VibrationValue*, void>)rumbleSlot;
                lock (_npads.RumbleSyncRoot)
                {
                    _rumblePermitted = _npads.VibrationPermitted;
                    _session = _rumbleSession();
                    for (int i = 0; i < NpadDevices.MaxControllers; i++) _npads.ResetRumble((PlayerIndex)i);
                    _npads.RumbleBeforeAccepted = ObserveSession;
                    _npads.RumbleAccepted = AcceptRumble;
                    _npads.RumblePermissionChanged = SetRumblePermitted;
                }
            }
            if (MotionExport(out nint motion))
            {
                _readMotion = (delegate* unmanaged<MotionSample*, int>)motion;
                _setMotionEnabled = (delegate* unmanaged<int, void>)(hooks.SetMotionEnabled != 0 ? hooks.SetMotionEnabled : NativeLibrary.GetExport(program, "s2a_pad_set_motion_enabled"));
                if (NativeLibrary.TryGetExport(program, "s2a_pad_read_motion_slot", out nint slotMotion))   // 平台例外：Mac / iOS 宿主（macos/front_mac.m、ios/slot_feedback.m）的可选导出
                    _readMotionSlot = (delegate* unmanaged<int, MotionSample*, int>)slotMotion;
                if (NativeLibrary.TryGetExport(program, "s2a_pad_read_motion_pair", out nint pair))   // 平台例外：Mac 宿主（macos/front_mac.m，Joy-Con HID 左右两路体感）专有的可选导出，同 s2a_pad_read_motion；iOS / 安卓宿主没有
                    _readMotionPair = (delegate* unmanaged<MotionSample*, int>)pair;
                if (Native.MotionBurst != 0)   // 补满采样：平台装配登记的批量体感源（Native.RegisterMotionBurst）；没登记走单笔路径
                    _readMotionBurst = (delegate* unmanaged<int, int, MotionSample*, int, int>)Native.MotionBurst;
            }
            if (NativeLibrary.TryGetExport(program, "s2a_pad_read_mouse_pair", out nint mousePair))   // 平台例外：Mac 宿主（macos/front_mac.m，Joy-Con 2 光学鼠标）专有的可选导出
                _readMousePair = (delegate* unmanaged<MouseSample*, int>)mousePair;
            if (NativeLibrary.TryGetExport(program, "s2a_pad_read_mouse_slot", out nint mouseSlot))   // 平台例外：同 s2a_pad_read_mouse_pair（Mac 宿主专有）
                _readMouseSlot = (delegate* unmanaged<int, MouseSample*, int>)mouseSlot;
            Console.Error.WriteLine($"[输入反馈] hooks rumble_pair={_setRumblePair != null} stop={_stopRumble != null} session={_rumbleSession != null} motion={_readMotion != null} motion_pair={_readMotionPair != null} motion_burst={_readMotionBurst != null} motion_enable={_setMotionEnabled != null} mouse={_readMousePair != null} player={(int)player} session={_session} permit={_rumblePermitted}");
        }

        public void Update(PlayerIndex player)
        {
            if (_setRumblePair != null) UpdateRumble();
            TickMotion(player);
        }

        // All rumble state, game requests and lease renewals share Npads' existing lock.
        private void ObserveSession()
        {
            ulong session = _rumbleSession();
            if (session != _session)
            {
                Console.Error.WriteLine($"[输入反馈] state player={(int)_rumblePlayer} session={_session}->{session} permit={_rumblePermitted}");
                _session = session;
                _left = _right = default;
                _slotRumble.Clear();
                _rumbleLogged = false;
                // A new session clears local state without truncating its connection cue.
                for (int i = 0; i < NpadDevices.MaxControllers; i++) _npads.ResetRumble((PlayerIndex)i);
            }
        }

        public void SetPlayer(PlayerIndex player)
        {
            lock (_npads.RumbleSyncRoot)
            {
                if (_stopped) return;
                if (_stopRumble != null) _stopRumble(_session);
                _rumblePlayer = player;
                _left = _right = default;
                _slotRumble.Clear();
                _rumbleLogged = false;
                for (int i = 0; i < NpadDevices.MaxControllers; i++) _npads.ResetRumble((PlayerIndex)i);
                if (_rumbleSession != null) ObserveSession();
            }
        }

        private void SetRumblePermitted(bool permitted)
        {
            if (_stopped) return;
            ObserveSession();
            Console.Error.WriteLine($"[输入反馈] permit player={(int)_rumblePlayer} session={_session} permit={permitted}");
            if (!permitted && (Vibrating(_left) || Vibrating(_right))) _stopRumble(_session);
            _left = _right = default;
            _rumblePermitted = permitted;
        }

        // Called synchronously for each permitted game request, before Npads' queue deduplication.
        private void AcceptRumble(PlayerIndex player, VibrationValue left, VibrationValue right)
        {
            if (_stopped) return;
            if (!_rumbleLogged && (Vibrating(left) || Vibrating(right)))
            {
                _rumbleLogged = true;
                Console.Error.WriteLine($"[输入反馈] first game rumble slot={(int)player} player={(int)_rumblePlayer} session={_session} permit={_rumblePermitted} L={left.AmplitudeLow}@{left.FrequencyLow}/{left.AmplitudeHigh}@{left.FrequencyHigh} R={right.AmplitudeLow}@{right.FrequencyLow}/{right.AmplitudeHigh}@{right.FrequencyHigh}");
            }
            if (player != _rumblePlayer)
            {
                SlotRumble(player, left, right);
                return;
            }
            if (_session == 0 || !_rumblePermitted) return;
            if ((left != _left || right != _right) &&
                (Vibrating(left) || Vibrating(right) || Vibrating(_left) || Vibrating(_right)))
            {
                SendPair(left, right);
                _left = left;
                _right = right;
                _renewAt = Stopwatch.GetTimestamp() + Stopwatch.Frequency / 4;
            }
        }

        // P1 以外的玩家：按槽位交给宿主（宿主 1 秒租约，同 P1 每 250 ms 续一次）；变了才发，停也发一次
        private void SlotRumble(PlayerIndex player, VibrationValue left, VibrationValue right)
        {
            if (_setRumbleSlot == null || !_rumblePermitted) return;
            int slot = InputPump.SlotOf(player);
            if (slot <= 0) return;
            _slotRumble.TryGetValue(slot, out var last);
            if (left == last.Left && right == last.Right) return;
            if (!Vibrating(left) && !Vibrating(right) && !Vibrating(last.Left) && !Vibrating(last.Right)) return;
            SendSlot(slot, left, right);
            _slotRumble[slot] = (left, right, Stopwatch.GetTimestamp() + Stopwatch.Frequency / 4);
        }
        private void SendSlot(int slot, VibrationValue left, VibrationValue right)
        {
            VibrationValue* values = stackalloc VibrationValue[2];
            values[0] = left;
            values[1] = right;
            _setRumbleSlot(slot, values);
        }

        private void UpdateRumble()
        {
            lock (_npads.RumbleSyncRoot)
            {
                if (_stopped) return;
                if (_setRumbleSlot != null && _rumblePermitted)
                {
                    long at = Stopwatch.GetTimestamp();
                    foreach (int slot in new List<int>(_slotRumble.Keys))
                    {
                        var r = _slotRumble[slot];
                        if (at < r.RenewAt || (!Vibrating(r.Left) && !Vibrating(r.Right))) continue;
                        SendSlot(slot, r.Left, r.Right);
                        _slotRumble[slot] = (r.Left, r.Right, at + Stopwatch.Frequency / 4);
                    }
                }
                // SetPrimary supplies the authoritative player under this lock; an older HID snapshot cannot undo it.
                ObserveSession();
                long now = Stopwatch.GetTimestamp();
                if (_session != 0 && _rumblePermitted && now >= _renewAt && (Vibrating(_left) || Vibrating(_right)))
                {
                    SendPair(_left, _right);
                    _renewAt = now + Stopwatch.Frequency / 4;
                }
            }
        }

        private static bool Vibrating(VibrationValue value) => value.AmplitudeLow > 0 || value.AmplitudeHigh > 0;
        private void SendPair(VibrationValue left, VibrationValue right)
        {
            VibrationValue* values = stackalloc VibrationValue[2];
            values[0] = left;
            values[1] = right;
            _setRumblePair(_session, values);
        }

        // Only the HID thread calls this; event wakes and heartbeats may share a native sample.
        // 六轴（StartSixAxisSensor）或 Switch 2 Npad IMU（hid 320）任一在用
        internal static bool IsMotionActive(NpadDevices npads) => npads != null && (npads.SixAxisActive || npads.Imu.Active);

        public void TickMotion(PlayerIndex player)
        {
            TickMouse(player);
            if (_readMotion == null || _stopped) return;
            ulong session = _rumbleSession != null ? _rumbleSession() : 0;
            if (player != _motionPlayer || session != _motionSession)
            {
                _motionPlayer = player;
                _motionSession = session;
                _motion = _motionRight = null; _burstLeft = _burstRight = null;
                _motionTimestamp = 0;
                _motionLogged = false;
                _driftLeft = new(); _driftRight = new();
                if (_motionPublished)
                {
                    _motionStates.Clear();
                    _npads.UpdateSixAxis(_motionStates);
                    _motionPublished = false;
                }
            }
            // 六轴（StartSixAxisSensor）或 Switch 2 Npad IMU（hid 320）任一在用就读体感
            bool enabled = IsMotionActive(_npads);
            if (enabled != _motionEnabled)
            {
                _setMotionEnabled(enabled ? 1 : 0);
                _motionEnabled = enabled;
            }
            _motionStates.Clear();
            MotionSample sample = default, sampleR = default;
            int known = 0, nPair = 0;
            if (enabled)
            {
                if (_readMotionPair != null)
                {
                    MotionSample* buf = stackalloc MotionSample[2];
                    nPair = _readMotionPair(buf);
                    if (nPair >= 1) { sample = buf[0]; known = 1; }
                    if (nPair >= 2) sampleR = buf[1];
                }
                else known = _readMotion(&sample);
            }
            if (!enabled)
            {
                _motion = _motionRight = null; _burstLeft = _burstRight = null;
                _motionTimestamp = 0;
                _slotMotion.Clear(); _p1States.Clear();
                if (_motionPublished)
                {
                    _npads.UpdateSixAxis(_motionStates);
                    _motionPublished = false;
                }
                return;
            }
            // 补满采样（可选导出，Mac HID 全报告）：宿主一次把 0x30 一包里的 3 组 IMU 给全，
            //   逐笔写进游戏（每笔 5 ms），对齐真机 200 Hz。宿主说这一格不是 HID 全报告源时回退单笔路径。
            if (_readMotionBurst != null && TickMotionBurst(player)) return;
            // P1：有新样本才重算（同改前），没新样本但别的玩家有时照带上一份
            bool fresh = false;
            if (known == 0) { _motion = _motionRight = null; _burstLeft = _burstRight = null; _motionTimestamp = 0; _p1States.Clear(); }
            else if (sample.TimestampUs != _motionTimestamp || nPair >= 2)
            {
                _motionTimestamp = sample.TimestampUs;
                if (!_motionLogged)
                {
                    _motionLogged = true;
                    Console.Error.WriteLine($"[输入反馈] first motion known={known} pair={nPair} player={(int)player} timestamp_us={sample.TimestampUs} accel_g=({sample.AccelerationX},{sample.AccelerationY},{sample.AccelerationZ}) gyro_deg_s=({sample.GyroX},{sample.GyroY},{sample.GyroZ})");
                }
                // 左右 Joy-Con 各一路：同一 PlayerId 连续两份，UpdateSixAxis 把第二份写入右手六轴；Npad IMU 左只写传感器 0、右只写传感器 1（单路时 -1：左右同一份）
                AddMotionState(player, sample, ref _motion, _orientation, _driftLeft, imuSensor: nPair >= 2 ? 0 : -1);
                if (nPair >= 2)
                    AddMotionState(player, sampleR, ref _motionRight, _orientationRight, _driftRight, imuSensor: 1);
                _p1States.Clear(); _p1States.AddRange(_motionStates);
                fresh = true;
            }
            else _motionStates.AddRange(_p1States);
            // P2 起：每位玩家自己的体感（#520）
            fresh |= AddSlotMotion();
            if (!fresh)
            {
                if (_motionStates.Count == 0 && _motionPublished) { _npads.UpdateSixAxis(_motionStates); _motionPublished = false; }
                return;
            }
            _npads.UpdateSixAxis(_motionStates);
            _motionPublished = true;
        }

        // 左右两只的单元（一代 Joy-Con 一对）一拍里第 i 笔：左 / 右各写自己这一拍的第几份，-1 = 这一路这笔没有新样本。
        //   两只各自走蓝牙、包到得不齐，一拍里常只有一只有新样本。改前这时把有样本的那只当单路写进左右两支传感器
        //   （或干脆挪进左路）：另一只的传感器突然收到方向相反那只的读数，游戏当成猛挥（实机：双手项目只是闪躲就判定成出手）
        internal static (int Left, int Right) PairBurstStep(int i, int nLeft, int nRight) => (i < nLeft ? i : -1, i < nRight ? i : -1);

        // 补满采样：宿主一次把 0x30 一包里的 3 组 IMU（相隔 5 ms）给全，逐笔写进游戏。
        //   单笔路径每帧（约 16 ms）只写一条，而游戏每条六轴记录的 DeltaTime 固定 5 ms —— 时间轴被压成 1/3；
        //   逐笔写既补回样本密度，也让那条 5 ms 名副其实（真机 200 Hz）。
        //   返回 true = 这一格由批量源接管（哪怕这拍没有新样本）；false = 宿主说没有批量源，回退单笔路径。
        private bool TickMotionBurst(PlayerIndex player)
        {
            MotionSample* left = stackalloc MotionSample[MotionBurstMax];
            MotionSample* right = stackalloc MotionSample[MotionBurstMax];
            int nl = _readMotionBurst(0, 0, left, MotionBurstMax);
            int nr = _readMotionBurst(0, 1, right, MotionBurstMax);
            if (nl < 0 && nr < 0) return false;
            bool pairSource = nl >= 0 && nr >= 0;   // 宿主只对左右两只的单元给副路（单只、Pro 的副路回 -1）
            int nLeft = Math.Max(nl, 0), nRight = Math.Max(nr, 0);
            if (!pairSource && nLeft == 0 && nRight > 0)   // 单路来源只在副路给了样本：当主路用
            {
                for (int i = 0; i < nRight; i++) left[i] = right[i];
                nLeft = nRight; nRight = 0;
            }
            int count = Math.Max(nLeft, nRight);
            if (count > 0 && !_burstLogged)
            {
                _burstLogged = true;
                Console.Error.WriteLine($"[输入反馈] 体感补满采样：每拍 {count} 笔（5 ms 间隔，对齐真机 200 Hz）");
            }
            if (count == 0)
            {
                // 这一拍没有新样本：绝不重放旧姿态。游戏侧 SetSixAxisState 每次调用都会追加一条 5 ms 记录，
                //   重放只会造出一批「姿态没变但时间照走」的伪样本，把时间轴又压歪（同单笔路径 !fresh 时不写）。
                _motionStates.Clear();
                _motionStates.AddRange(_p1States);
                bool fresh = AddSlotMotion();
                if (fresh) { _npads.UpdateSixAxis(_motionStates); _motionPublished = true; }
                else if (_motionStates.Count == 0 && _motionPublished) { _npads.UpdateSixAxis(_motionStates); _motionPublished = false; }
                return true;
            }
            // 其他玩家照旧只走单笔通道：一拍只积分一次，缓存下来逐笔带上。
            //   不能在循环里每笔都调 AddSlotMotion —— 一对 Joy-Con 的槽位来源时间戳不变却会被重复积分，幅度放大 count 倍；
            //   又不能不带 —— UpdateSixAxis 会把没出现在列表里的玩家判成掉线。
            _motionStates.Clear();
            AddSlotMotion();
            SixAxisInput[] slotStates = _motionStates.ToArray();
            if (pairSource)
            {
                for (int i = 0; i < count; i++)
                {
                    var (li, ri) = PairBurstStep(i, nLeft, nRight);
                    _motionStates.Clear();
                    if (li >= 0)
                    {
                        AddMotionState(player, left[li], ref _motion, _orientation, _driftLeft, imuSensor: 0);
                        _burstLeft = _motionStates[^1];
                        _motionTimestamp = left[li].TimestampUs;
                    }
                    if (ri >= 0)
                    {
                        AddMotionState(player, right[ri], ref _motionRight, _orientationRight, _driftRight, imuSensor: 1);
                        _burstRight = _motionStates[^1];
                    }
                    _motionStates.Clear();
                    if (_burstLeft is { } ls)   // 六轴一对要左右连着两份（左在前）：这一笔没新样本的那一路带它上一份
                    {
                        _motionStates.Add(ls);
                        if (_burstRight is { } rs) _motionStates.Add(rs);
                    }
                    _p1States.Clear();
                    _p1States.AddRange(_motionStates);
                    _motionStates.AddRange(slotStates);
                    _npads.UpdateSixAxis(_motionStates);
                    _motionPublished = true;
                }
                return true;
            }
            // 单路来源（单只 / Pro）：上面已把样本放在主路，左右两支传感器写同一份（imuSensor -1）
            for (int i = 0; i < nLeft; i++)
            {
                _motionStates.Clear();
                MotionSample l = left[i];
                AddMotionState(player, l, ref _motion, _orientation, _driftLeft, imuSensor: -1);
                _p1States.Clear();
                _p1States.AddRange(_motionStates);
                _motionTimestamp = l.TimestampUs;
                _motionStates.AddRange(slotStates);
                _npads.UpdateSixAxis(_motionStates);
                _motionPublished = true;
            }
            return true;
        }

        // P1 以外的玩家按槽位读体感（宿主 s2a_pad_read_motion_slot），加进这一拍的六轴列表；有新样本回 true
        private bool AddSlotMotion()
        {
            if (_readMotionSlot == null) return false;
            bool fresh = false;
            MotionSample* buf = stackalloc MotionSample[2];
            for (int slot = 1; slot < InputPump.Pads; slot++)
            {
                PlayerIndex who = InputPump.PlayerAt(slot);
                int n = who == PlayerIndex.Unknown ? 0 : _readMotionSlot(slot, buf);
                if (n == 0) { _slotMotion.Remove(slot); continue; }
                if (!_slotMotion.TryGetValue(slot, out SlotMotion state)) _slotMotion[slot] = state = new SlotMotion();
                if (buf[0].TimestampUs == state.Timestamp && n < 2) { _motionStates.AddRange(state.Last); continue; }
                state.Timestamp = buf[0].TimestampUs;
                int before = _motionStates.Count;
                AddMotionState(who, buf[0], ref state.Left, state.Orientation, state.DriftLeft, imuSensor: n >= 2 ? 0 : -1);
                if (n >= 2) AddMotionState(who, buf[1], ref state.Right, state.OrientationRight, state.DriftRight, imuSensor: 1);
                state.Last.Clear(); state.Last.AddRange(_motionStates.GetRange(before, _motionStates.Count - before));
                fresh = true;
            }
            return fresh;
        }

        // Joy-Con 2 光学鼠标 → 游戏的 Jcms 缓冲（hid 3110，NpadJcms）：游戏靠「已连接」位认 Joy-Con 2，靠位移玩鼠标操作的项目。
        //   连着 Joy-Con 2 就每次都写一笔（没有鼠标读数时位移 0）；Joy-Con 2 不在了写一笔未连接
        private void TickMouse(PlayerIndex player)
        {
            if (_readMousePair == null || _stopped) return;
            MouseSample* m = stackalloc MouseSample[2];
            _mouseEntries.Clear();
            int npadId = player >= PlayerIndex.Player1 && player <= PlayerIndex.Player8 ? (int)player : 0;
            if (_readMousePair(m) > 0)
            {
                if (!_mouseLogged && (m[0].Known != 0 || m[1].Known != 0))
                {
                    _mouseLogged = true;
                    Console.Error.WriteLine($"[输入反馈] first mouse npad={npadId} L=({(m[0].Side == 0 ? $"{m[0].X},{m[0].Y} d{m[0].Distance} k{m[0].Known}" : "-")}) R=({(m[1].Side == 1 ? $"{m[1].X},{m[1].Y} d{m[1].Distance} k{m[1].Known}" : "-")})");
                }
                _mouseEntries.Add(MouseEntry(npadId, player, m));
            }
            // P2 起：各自的 Joy-Con 2 写在各自的手柄号上（改前只写 P1，两人横握各一只的项目游戏认不出 P2 的 Joy-Con 2、一直提示要连）
            for (int slot = 1; _readMouseSlot != null && slot < InputPump.Pads; slot++)
            {
                PlayerIndex who = InputPump.PlayerAt(slot);
                if (who < PlayerIndex.Player1 || who > PlayerIndex.Player8 || _readMouseSlot(slot, m) == 0) continue;
                _mouseEntries.Add(MouseEntry((int)who, who, m));
            }
            if (_mouseEntries.Count == 0)
            {
                if (_mouseConnected) _npads.Jcms.Disconnect();
                _mouseConnected = false;
                _npads.SetJoycon2(false);
                return;
            }
            _mouseConnected = true;
            _npads.SetJoycon2(true);   // 样式加 Joy-Con 2 位（NpadDevices.Joycon2Style）：只收 Joy-Con 2 的场景游戏才认
            if (_npads.Jcms.Active) _npads.Jcms.PushMany(_mouseEntries);
        }
        private NpadJcms.Entry MouseEntry(int npadId, PlayerIndex player, MouseSample* m) => new()
        {
            NpadId = npadId,
            Left = new() { Present = m[0].Side == 0, Known = m[0].Known != 0, X = m[0].X, Y = m[0].Y, OnSurface = m[0].Distance == 0 },
            Right = new() { Present = m[1].Side == 1, Known = m[1].Known != 0, X = m[1].X, Y = m[1].Y, OnSurface = m[1].Distance == 0 },
            TimestampUs = m[0].Side == 0 ? m[0].TimestampUs : m[1].TimestampUs,
            Pair = player <= PlayerIndex.Handheld && NpadDevices.Base(_npads.StyleOf(player)) == NpadStyleTag.JoyDual,   // 一对：游戏左右两侧都查
        };

        // 体感上下 / 左右反过来（#1551，启动设置 motionInvertY / motionInvertX → S2A_MOTION_INVERT_Y / _X）：按 Switch 坐标，
        //   上下（俯仰）是绕 X 轴的角速度、左右（偏航）是绕 Z 轴的，取反后再进姿态融合与游戏；加速度不动（重力方向不变）。
        //   起局时读一次，所有玩家、左右两路同一口径
        private static readonly bool s_invertPitch = Environment.GetEnvironmentVariable("S2A_MOTION_INVERT_Y") == "1";
        private static readonly bool s_invertYaw = Environment.GetEnvironmentVariable("S2A_MOTION_INVERT_X") == "1";

        // 体感诊断（#1671：一代 Joy-Con 的宿主坐标是否与 Joy-Con 2 原始坐标一致、静止误触发）：诊断码 DM_MOTION_LOG=1（开发用 S2A_MOTION_LOG=1）
        //   打开后每位玩家每一路每秒一行：宿主换算后、写进游戏 IMU 前的加速度均值、扣零偏后的角速度均值与峰值、当前零偏、样式。
        //   玩家按固定姿势顺序各停几秒，读数逐段对照预期轴向；不开时只多一次空引用判断
        private static readonly MotionDiagLog s_motionLog =
            Environment.GetEnvironmentVariable("DM_MOTION_LOG") == "1" || Environment.GetEnvironmentVariable("S2A_MOTION_LOG") == "1" ? new MotionDiagLog() : null;

        private void MotionLogAdd(PlayerIndex player, int imuSensor, Vector3 accel, Vector3 gyro, GyroZeroDrift drift, ulong timestampUs)
        {
            string line = s_motionLog.Add((int)player, imuSensor, _npads.StyleOf(player).ToString(), accel, gyro, drift.Bias, drift.Learned, (long)timestampUs);
            if (line != null) Console.Error.WriteLine(line);
        }

        private void AddMotionState(PlayerIndex player, MotionSample sample, ref MotionInput motion, float[] orientation, GyroZeroDrift drift, int imuSensor)
        {
            if (s_invertPitch) sample.GyroX = -sample.GyroX;
            if (s_invertYaw) sample.GyroZ = -sample.GyroZ;
            Vector3 accel = new(SixAxisSensorIc.ClampAcceleration(sample.AccelerationX), SixAxisSensorIc.ClampAcceleration(sample.AccelerationY), SixAxisSensorIc.ClampAcceleration(sample.AccelerationZ));
            // 扣掉手柄自身的陀螺零偏（GyroZeroDrift：静止时学），再进姿态积分与游戏的六轴 / IMU（#1935、D-BYT6）
            bool learned = drift.Learned;
            Vector3 raw = drift.Apply(accel, new Vector3(sample.GyroX, sample.GyroY, sample.GyroZ), sample.TimestampUs);
            if (drift.Learned && !learned)
                Console.Error.WriteLine($"[输入反馈] 陀螺零偏 player={(int)player} {(imuSensor == 1 ? "右" : "左")}路 学到 ({drift.Bias.X:F2},{drift.Bias.Y:F2},{drift.Bias.Z:F2}) 度/秒");
            Vector3 gyro = new(SixAxisSensorIc.ClampAngularRate(raw.X), SixAxisSensorIc.ClampAngularRate(raw.Y), SixAxisSensorIc.ClampAngularRate(raw.Z));
            if (s_motionLog != null) MotionLogAdd(player, imuSensor, accel, gyro, drift, sample.TimestampUs);
            _npads.PushImu(player, accel, gyro, sample.TimestampUs, imuSensor);
            if (motion != null && (sample.TimestampUs < motion.TimeStamp || sample.TimestampUs - motion.TimeStamp > 250_000))
                motion = null;
            motion ??= new MotionInput();
            if (sample.TimestampUs != motion.TimeStamp)
                motion.Update(accel, gyro, sample.TimestampUs, 100, 0);
            Matrix4x4 m = motion.GetOrientation();
            orientation[0] = m.M11; orientation[1] = m.M12; orientation[2] = m.M13;
            orientation[3] = m.M21; orientation[4] = m.M22; orientation[5] = m.M23;
            orientation[6] = m.M31; orientation[7] = m.M32; orientation[8] = m.M33;
            _motionStates.Add(new SixAxisInput
            {
                PlayerId = player,
                Accelerometer = motion.Accelerometer,
                Gyroscope = motion.Gyroscrope * 0.0027f,
                Rotation = motion.Rotation * 0.0027f,
                Orientation = orientation,
            });
        }

        public void Stop()
        {
            lock (_npads.RumbleSyncRoot)
            {
                if (_stopped) return;
                _stopped = true;
                if (_setRumblePair != null)
                {
                    _npads.RumbleBeforeAccepted = null;
                    _npads.RumbleAccepted = null;
                    _npads.RumblePermissionChanged = null;
                    _stopRumble(_session);
                }
                _left = _right = default;
                for (int i = 0; i < NpadDevices.MaxControllers; i++) _npads.ResetRumble((PlayerIndex)i);
            }
            // Jcms 与样式里的 Joy-Con 2 位都留着：反馈对象随焦点 / 会话重建，手柄本身没换。原先这里写「未连接」，
            //   游戏失焦片刻就以为 Joy-Con 2 拔了、拉起手柄设置（11-12 实机：之后小程序认不了 Joy-Con 2 位、游戏反复重开卡住）
            _mouseConnected = false;
            if (_setMotionEnabled != null) _setMotionEnabled(0);
            _motion = _motionRight = null; _burstLeft = _burstRight = null;
            _motionTimestamp = 0;
            _motionEnabled = false;
            if (_motionPublished)
            {
                _motionStates.Clear();
                _npads.UpdateSixAxis(_motionStates);
                _motionPublished = false;
            }
        }
    }
}
