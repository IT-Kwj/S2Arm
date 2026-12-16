#nullable disable
using Ryujinx.Common.Logging;
using Ryujinx.Common.Memory;
using Ryujinx.Graphics.Nvdec.FFmpeg.H264;
using Ryujinx.Graphics.Video;
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;

namespace Ryujinx.Graphics.Nvdec.Android
{
    // The native decoder owns DPB and output storage. Nvdec consumes this borrowed
    // I420 view synchronously in SurfaceWriter before the next Decode/Dispose.
    public sealed unsafe partial class AvcH264Decoder : IH264Decoder
    {
        private const string Lib = "s2arm_android";
        [StructLayout(LayoutKind.Sequential)]
        internal struct Config { public uint Abi, Size, Width, Height; }
        [StructLayout(LayoutKind.Sequential)]
        internal struct Diagnostic
        {
            public uint Abi, Size, Stage;
            public int Code, Status;
            public uint Error, Consumed, Decoded, Output, InputToken, OutputToken, Width, Height, Generation;
            public static Diagnostic New() => new() { Abi = 1, Size = (uint)sizeof(Diagnostic) };
        }
        [StructLayout(LayoutKind.Sequential)]
        internal struct NativePlane
        {
            public nint Data;
            public ulong Capacity;
            public uint Width, Height, Stride, Reserved;
        }
        [StructLayout(LayoutKind.Sequential)]
        internal struct View
        {
            public uint Abi, Size, Format, Progressive, Token, Generation;
            public NativePlane Y, U, V;
        }
        [LibraryImport(Lib)] private static partial int s2a_avc_create(in Config config, out nint handle, ref Diagnostic diagnostic);
        [LibraryImport(Lib)] private static partial int s2a_avc_decode(nint handle, byte* au, uint length, byte* sps, uint spsLength, byte* pps, uint ppsLength, uint token, ref Diagnostic diagnostic);
        [LibraryImport(Lib)] private static partial int s2a_avc_planes(nint handle, uint token, ref View view, ref Diagnostic diagnostic);
        [LibraryImport(Lib)] private static partial int s2a_avc_destroy(nint handle, ref Diagnostic diagnostic);
        [LibraryImport(Lib)] private static partial nint s2a_avc_provenance();

        private static readonly bool AbiLayoutValid = sizeof(Config) == 16 && sizeof(Diagnostic) == 56 && sizeof(NativePlane) == 32 && sizeof(View) == 120 && Marshal.OffsetOf<NativePlane>(nameof(NativePlane.Capacity)) == 8;
        // Must match HEADER_MAX in s2a_avc.c. The work buffer is larger than one
        // parameter set because both reconstructed sets are written back to back;
        // worst-case 224 scaling-list deltas take under 1 KiB, so 0x800 bounds the
        // writer and any oversize result is mapped to a red failure below.
        private const int HeaderMax = 0x200;
        private readonly byte[] _headers = new byte[0x800];
        private nint _handle;
        private uint _token;
        private AvcSurface _bound;
        private bool _failed, _disposed;
        private ulong _failures;
        // 重建 SPS 的 max_num_ref_frames 就是 libavc 的滑窗大小，必须等于码流真实值。码流 SPS 不进 Nvdec（参数集在元数据里），
        //   元数据也没有这个字段（上游恒 0 → 重建写 16）。写大了：libavc 比编码器多留旧参考帧，码流里夹自适应标记（MMCO）的帧不走滑窗、
        //   旧帧越积越老，帧号回绕后与当前帧同帧号，libavc 滑窗把它当同一帧的另一场不淘汰，参考帧涨到 17 张占满图像缓冲，报 0x461；
        //   回绕前多出的旧帧也会挤进 B 帧参考表、解错而不报错（写 N+1 一样错）。写小了：淘汰编码器还要用的帧。
        // 真值来自游戏侧驱动的参考表（元数据 dpb[16] 里标为参考的条目数 = 真实解码过程当前持有的参考帧数，DpbRefFrames）：
        //   滑窗只在参考帧数到上限时淘汰，所以「上一帧是参考帧、这一帧的参考数却没涨」那一刻就看到了上限（被 MMCO 提前淘汰时看到的
        //   最大值同样与真值等价：真实过程从没超过它）。看到之前两边都还没淘汰过、按 16 解与按真值解逐帧相同；看到时从 IDR 起按真值
        //   重解缓存的帧（整个 GOP，上限 GopCap），只交这一帧。定值后参考数又超过当前值（自适应标记把参考数压低、探测低估了）就重回 16、
        //   重新找顶。判据逐条与苹果端（VideoToolboxH264Decoder.DpbStep）同一判据，两端同一套算法。参考表全空（驱动没填）时保持 16、打一行
        private const int ProbeFrames = 33, SafeRefFrames = 16, GopCap = 16 << 20;
        private byte[] _gop = Array.Empty<byte>();
        private int[] _gopEnds = Array.Empty<int>();
        private H264PictureInfo[] _gopInfo = Array.Empty<H264PictureInfo>();
        private int _gopLen, _gopCount;
        private bool _gopValid;
        private DpbProbe _dpb;
        private uint _refFrames = SafeRefFrames;
        private bool _noDpbLogged;
        // 一帧解失败只毁掉当前上下文：IDR 重建全部解码状态，等到下一个 IDR 用新上下文接着解，不让一帧坏掉整段视频
        private bool _waitIdr, _inputLogged;
        public bool IsHardwareAccelerated => false;
        public ISurface CreateSurface(int width, int height) => new AvcSurface(width, height);

        // Nvdec's H.264 PictureInfo exposes no FMO/ASO fields: Convert() always
        // supplies NumSliceGroupsMinus1=0 and FmoAsoEnable=false. FMO/ASO is
        // therefore not claimed as a production preflight; only an in-band FMO
        // PPS is rejected, by the shim's PPS parser (see codecs/README.md).
        internal static bool Supported(ref H264PictureInfo info) =>
            info.ChromaFormatIdc == 1 && info.FrameMbsOnlyFlag && !info.FieldPicFlag &&
            !info.MbAdaptiveFrameFieldFlag &&
            (info.PicOrderCntType == 0 || info.PicOrderCntType == 2) &&
            info.Log2MaxFrameNumMinus4 <= 12 && info.Log2MaxPicOrderCntLsbMinus4 <= 12 &&
            info.NumRefFrames <= 16 && info.PicWidthInMbsMinus1 < 512 && info.PicHeightInMapUnitsMinus1 < 512 &&
            info.NumRefIdxL0ActiveMinus1 <= 31 && info.NumRefIdxL1ActiveMinus1 <= 31 &&
            info.WeightedBipredIdc <= 2 && info.PicInitQpMinus26 >= -26 && info.PicInitQpMinus26 <= 25 &&
            info.ChromaQpIndexOffset >= -12 && info.ChromaQpIndexOffset <= 12 &&
            info.SecondChromaQpIndexOffset >= -12 && info.SecondChromaQpIndexOffset <= 12;

        private bool Fail(string reason, Diagnostic diagnostic = default)
        {
            _failures++;
            if (!_failed)
            {
                Logger.Error?.Print(LogClass.Nvdec, $"【红】Nvdec H264 backend=libavc stage={diagnostic.Stage} reason={reason} rid={RuntimeInformation.RuntimeIdentifier} code={diagnostic.Code} status={diagnostic.Status} error=0x{diagnostic.Error:x} consumed={diagnostic.Consumed} decoded={diagnostic.Decoded} output={diagnostic.Output} token={diagnostic.InputToken}/{diagnostic.OutputToken} size={diagnostic.Width}x{diagnostic.Height}");
            }
            _failed = true;
            return false;
        }

        // 解码失败（码流 / libavc 报错）：打红、丢掉这个上下文（shim 出错后整个句柄作废），等下一个 IDR 新建；
        //   参考帧数回到安全值重新探测
        private bool Drop(string reason, Diagnostic diagnostic)
        {
            _failures++;
            if (!_waitIdr)
            {
                Logger.Error?.Print(LogClass.Nvdec, $"【红】Nvdec H264 backend=libavc stage={diagnostic.Stage} reason={reason} rid={RuntimeInformation.RuntimeIdentifier} code={diagnostic.Code} status={diagnostic.Status} error=0x{diagnostic.Error:x} consumed={diagnostic.Consumed} decoded={diagnostic.Decoded} output={diagnostic.Output} token={diagnostic.InputToken}/{diagnostic.OutputToken} size={diagnostic.Width}x{diagnostic.Height} refs={_refFrames}，等下一个 IDR 重建");
            }
            _waitIdr = true;
            _gopValid = false;
            _refFrames = SafeRefFrames;
            nint handle = _handle; _handle = 0;
            if (handle != 0)
            {
                Diagnostic ignored = Diagnostic.New();
                s2a_avc_destroy(handle, ref ignored);
            }
            return false;
        }

        // 首次解码失败时打一份输入，离线就能用 android/codecs/tests 复现预检：重建的参数集原样、每个 NAL 的位置 / 类型 / 长度 / 头尾字节、
        //   NAL 内第一个不合规的防竞争字节（00 00 03 后跟 >3 或在 NAL 末尾）、元数据里的缩放表。每个解码器只打一次（之后的失败只打红行）。
        private static string Hex(ReadOnlySpan<byte> s) => Convert.ToHexString(s);
        private static void LogInput(ReadOnlySpan<byte> headers, int split, ReadOnlySpan<byte> bs, ref H264PictureInfo info)
        {
            Logger.Error?.Print(LogClass.Nvdec, $"Nvdec H264 输入：sps={Hex(headers[..split])} pps={Hex(headers[split..])} au={bs.Length} 字节 scaling={(info.ScalingMatrixPresent ? 1 : 0)} t8x8={(info.Transform8x8ModeFlag ? 1 : 0)} poc={info.PicOrderCntType} entropy={(info.EntropyCodingModeFlag ? 1 : 0)}");
            if (info.ScalingMatrixPresent)
            {
                Span<Array16<byte>> l4 = info.ScalingLists4x4.AsSpan(); Span<Array64<byte>> l8 = info.ScalingLists8x8.AsSpan();
                Logger.Error?.Print(LogClass.Nvdec, $"Nvdec H264 缩放表：4x4={Hex(l4[0].AsSpan())},{Hex(l4[1].AsSpan())},{Hex(l4[2].AsSpan())},{Hex(l4[3].AsSpan())},{Hex(l4[4].AsSpan())},{Hex(l4[5].AsSpan())} 8x8={Hex(l8[0].AsSpan())},{Hex(l8[1].AsSpan())}");
            }
            int i = 0, n = 0;
            while (n < 24)
            {
                while (i + 2 < bs.Length && !(bs[i] == 0 && bs[i + 1] == 0 && bs[i + 2] == 1)) i++;
                if (i + 3 >= bs.Length) break;
                int start = i + 3, end = start;
                while (end + 2 < bs.Length && !(bs[end] == 0 && bs[end + 1] == 0 && (bs[end + 2] == 1 || (end + 3 < bs.Length && bs[end + 2] == 0 && bs[end + 3] == 1)))) end++;
                if (end + 2 >= bs.Length) end = bs.Length;
                int trim = end; while (trim > start && bs[trim - 1] == 0) trim--;
                ReadOnlySpan<byte> v = bs[start..trim];
                int badEp = -1;
                for (int j = 2, z = 0; j < v.Length; j++)
                {
                    z = v[j - 1] == 0 && v[j - 2] == 0 ? 2 : 0;
                    if (z == 2 && v[j] == 3 && (j + 1 == v.Length || v[j + 1] > 3)) { badEp = j; break; }
                }
                Logger.Error?.Print(LogClass.Nvdec, $"Nvdec H264 NAL#{n} 起点={i} 类型={(v.Length > 0 ? v[0] & 31 : -1)} 长={v.Length} 头={Hex(v[..Math.Min(24, v.Length)])} 尾={Hex(v[Math.Max(0, v.Length - 8)..])} 坏防竞争={badEp}");
                i = end; n++;
            }
            if (n == 0) Logger.Error?.Print(LogClass.Nvdec, $"Nvdec H264 没找到起始码：头={Hex(bs[..Math.Min(32, bs.Length)])}");
        }

        // 解码结局统计（同 VP9 的 mc-vp9 outcome）：每 300 帧一行，帧数 / 失败数 / 尺寸 / 每帧解码耗时（均值、最大、超 33 ms 的帧数）。
        //   软解成功时不打任何行，诊断里看不出视频卡顿是不是解码跟不上（#3261）；这一行给出判据
        private const int ReportEvery = 300;
        private long _winTicks, _winMaxTicks;
        private int _winFrames, _winFailed, _winSlow, _winWidth, _winHeight;
        private ulong _totalFrames;

        public bool Decode(ref H264PictureInfo info, ISurface output, ReadOnlySpan<byte> bitstream)
        {
            long t0 = Stopwatch.GetTimestamp();
            bool ok = DecodeCore(ref info, output, bitstream);
            long dt = Stopwatch.GetTimestamp() - t0;
            _winFrames++; _totalFrames++;
            if (!ok) _winFailed++;
            _winTicks += dt;
            if (dt > _winMaxTicks) _winMaxTicks = dt;
            if (dt * 1000 > 33L * Stopwatch.Frequency) _winSlow++;
            _winWidth = ((int)info.PicWidthInMbsMinus1 + 1) * 16;
            _winHeight = ((int)info.PicHeightInMapUnitsMinus1 + 1) * 16;
            if (_winFrames >= ReportEvery) ReportOutcome();
            return ok;
        }

        private void ReportOutcome()
        {
            double ms = 1000.0 / Stopwatch.Frequency;
            Logger.Info?.Print(LogClass.Nvdec,
                $"avc-h264 outcome: frames={_totalFrames} window={_winFrames} failed={_winFailed} size={_winWidth}x{_winHeight} " +
                $"decode_ms avg={_winTicks * ms / _winFrames:F1} max={_winMaxTicks * ms:F1} over33ms={_winSlow}");
            _winTicks = _winMaxTicks = 0;
            _winFrames = _winFailed = _winSlow = 0;
        }

        private bool DecodeCore(ref H264PictureInfo info, ISurface output, ReadOnlySpan<byte> bitstream)
        {
            _bound?.Detach();
            _bound = null;
            if (_failed) { _failures++; return false; }
            if (_disposed || output is not AvcSurface surface || surface.Disposed || !Supported(ref info) || bitstream.IsEmpty)
            {
                return Fail("unsupported input or decoder/surface state");
            }
            try
            {
                int width = checked(((int)info.PicWidthInMbsMinus1 + 1) * 16);
                int height = checked(((int)info.PicHeightInMapUnitsMinus1 + 1) * 16);
                if (surface.Width != width || surface.Height != height) return Fail("requested surface dimensions");
                if (!AbiLayoutValid) return Fail("ABI layout");
                Diagnostic diagnostic = Diagnostic.New();
                if (_handle == 0)
                {
                    Config config = new() { Abi = 1, Size = (uint)sizeof(Config), Width = (uint)width, Height = (uint)height };
                    if (s2a_avc_create(in config, out _handle, ref diagnostic) != 0 || _handle == 0) return Fail("create", diagnostic);
                    // Keep the provenance marker in the final stripped ELF. This also
                    // detects an incompatible dynamic development library at runtime.
                    if (Marshal.PtrToStringUTF8(s2a_avc_provenance()) != "S2ARM_LIBAVC_d380d04a78c6c08702e36aca86d0fd4baee390f9") return Fail("source provenance");
                }
                bool idr = HasIdr(bitstream);
                if (_waitIdr)
                {
                    if (!idr) { _failures++; return false; }
                    _waitIdr = false;
                }
                if (idr) { _dpb = default; _gopLen = _gopCount = 0; _gopValid = true; }
                if (_gopValid) Remember(ref info, bitstream);
                int target = DpbStep(ref _dpb, info.DpbRefFrames, IsReference(bitstream), (int)_refFrames);
                if (_dpb.Count == ProbeFrames && _dpb.Max == 0 && !_noDpbLogged)
                {
                    _noDpbLogged = true;
                    Logger.Warning?.Print(LogClass.Nvdec, $"Nvdec H264：IDR 起 {ProbeFrames} 帧元数据参考表都是空的，参考帧数取不到，按 {_refFrames} 解");
                }
                // 换参数集只能从 IDR 重来：缓存第 0 帧就是 IDR，按新值把前面的帧重解一遍（不出图），这一帧照常出图。
                //   GOP 超过 GopCap 没缓存全就不换（与苹果端一致：这一段维持原值，下一个 IDR 起重新探测）
                if (target != 0 && _gopValid)
                {
                    _refFrames = (uint)target;
                    for (int i = 0, start = 0; i < _gopCount - 1; start = _gopEnds[i++])
                    {
                        if (!Submit(_gopInfo[i], _gop.AsSpan(start, _gopEnds[i] - start), surface, false)) return false;
                    }
                }
                return Submit(info, bitstream, surface, true);
            }
            catch (Exception error) when (error is DllNotFoundException or EntryPointNotFoundException or BadImageFormatException or OverflowException or OutOfMemoryException or IndexOutOfRangeException)
            {
                return Fail(error.GetType().Name);
            }
        }

        private bool Submit(H264PictureInfo info, ReadOnlySpan<byte> bitstream, AvcSurface surface, bool output)
        {
            info.NumRefFrames = _refFrames;
            Diagnostic diagnostic = Diagnostic.New();
            Span<byte> headers = SpsAndPpsReconstruction.Reconstruct(ref info, _headers);
            int split = 0;
            for (int i = 4; i + 3 < headers.Length; i++)
            {
                if (headers[i] == 0 && headers[i + 1] == 0 && headers[i + 2] == 1 && (headers[i + 3] & 31) == 8) { split = i; break; }
            }
            if (split == 0) return Fail("reconstructed parameter sets");
            if (split > HeaderMax || headers.Length - split > HeaderMax) return Fail("reconstructed parameter set length");
            uint token = unchecked(++_token);
            fixed (byte* data = bitstream, header = headers)
            {
                if (s2a_avc_decode(_handle, data, checked((uint)bitstream.Length), header, (uint)split, header + split, (uint)(headers.Length - split), token, ref diagnostic) != 0)
                {
                    if (!_inputLogged) { _inputLogged = true; LogInput(headers, split, bitstream, ref info); }
                    return Drop("decode", diagnostic);
                }
            }
            if (!output) return true;
            View view = new() { Abi = 1, Size = (uint)sizeof(View) };
            if (s2a_avc_planes(_handle, token, ref view, ref diagnostic) != 0 || !surface.Attach(in view, token)) return Drop("output view", diagnostic);
            _bound = surface;
            return true;
        }

        // 缓存 IDR 起的整个 GOP（码流 + 元数据），缓冲只在不够时翻倍，稳态零分配；超过 GopCap 就放弃这一段的重解
        private void Remember(ref H264PictureInfo info, ReadOnlySpan<byte> bitstream)
        {
            if (_gopLen + bitstream.Length > GopCap) { _gopValid = false; return; }
            if (_gopLen + bitstream.Length > _gop.Length) Array.Resize(ref _gop, Math.Max(Math.Max(_gop.Length * 2, 0x40000), _gopLen + bitstream.Length));
            if (_gopCount == _gopEnds.Length)
            {
                int size = Math.Max(_gopEnds.Length * 2, 64);
                Array.Resize(ref _gopEnds, size);
                Array.Resize(ref _gopInfo, size);
            }
            bitstream.CopyTo(_gop.AsSpan(_gopLen));
            _gopLen += bitstream.Length;
            _gopInfo[_gopCount] = info;
            _gopEnds[_gopCount++] = _gopLen;
        }

        // 参考表探测：IDR 起逐帧喂「这一帧解码时驱动参考表里的参考帧数」和「这一帧本身是不是参考帧」，返回新定的参考帧数（0 = 不变）。
        //   与苹果端同一判据（VideoToolboxH264Decoder.DpbStep 逐条对齐）：参考数最大值超过当前值 → 回 16（还没淘汰过，与真值等价）并重新找顶，
        //   定值后也照判（自适应标记压低参考数造成的低估由此纠正）；未定值时上一帧是参考帧而参考数没涨 → 到顶，最大值就是真值
        internal struct DpbProbe
        {
            public uint Max, Last;
            public bool LastRef, Done;
            public int Count;
        }

        internal static int DpbStep(ref DpbProbe p, uint dpb, bool reference, int current)
        {
            int target = 0;
            if (p.Count++ > 0)
            {
                p.Max = Math.Max(p.Max, dpb);
                if (p.Max > current)
                {
                    target = SafeRefFrames;
                    p.Done = false;
                }
                else if (!p.Done && p.LastRef && dpb <= p.Last && p.Max != 0)
                {
                    target = (int)Math.Min(p.Max, SafeRefFrames);
                    p.Done = true;
                }
            }
            p.LastRef = reference;
            p.Last = dpb;
            return target == current ? 0 : target;
        }

        private static bool NextNal(ReadOnlySpan<byte> bs, ref int pos, out ReadOnlySpan<byte> nal)
        {
            nal = default;
            int i = pos;
            while (i + 2 < bs.Length && !(bs[i] == 0 && bs[i + 1] == 0 && bs[i + 2] == 1)) i++;
            if (i + 3 >= bs.Length) { pos = bs.Length; return false; }
            int start = i + 3, end = start;
            while (end + 2 < bs.Length && !(bs[end] == 0 && bs[end + 1] == 0 && bs[end + 2] <= 1)) end++;
            if (end + 2 >= bs.Length) end = bs.Length;
            pos = end;
            while (end > start && bs[end - 1] == 0) end--;
            nal = bs[start..end];
            return nal.Length > 0;
        }

        private static bool HasIdr(ReadOnlySpan<byte> bs)
        {
            int pos = 0;
            while (pos < bs.Length)
            {
                if (NextNal(bs, ref pos, out ReadOnlySpan<byte> nal) && (nal[0] & 31) == 5) return true;
            }
            return false;
        }

        private static bool IsReference(ReadOnlySpan<byte> bs)
        {
            int pos = 0;
            while (pos < bs.Length)
            {
                if (NextNal(bs, ref pos, out ReadOnlySpan<byte> nal) && ((nal[0] & 31) == 1 || (nal[0] & 31) == 5)) return (nal[0] & 0x60) != 0;
            }
            return false;
        }

        public void Dispose()
        {
            if (_disposed) return;
            _disposed = true;
            _bound?.Detach(); _bound = null;
            nint handle = _handle; _handle = 0;
            if (handle == 0) return;
            try
            {
                Diagnostic diagnostic = Diagnostic.New();
                if (s2a_avc_destroy(handle, ref diagnostic) != 0) Fail("destroy", diagnostic);
            }
            catch (Exception error) when (error is DllNotFoundException or EntryPointNotFoundException or BadImageFormatException)
            {
                Fail(error.GetType().Name);
            }
        }
    }

    internal sealed class AvcSurface(int width, int height) : ISurface
    {
        private AvcH264Decoder.View _view;
        internal bool Disposed { get; private set; }
        public int Width { get; } = width;
        public int Height { get; } = height;
        public int Stride => checked((int)_view.Y.Stride);
        public int UvWidth => (Width + 1) / 2;
        public int UvHeight => (Height + 1) / 2;
        public int UvStride => checked((int)_view.U.Stride);
        public FrameField Field => FrameField.Progressive;
        public Plane YPlane => new(_view.Y.Data, checked((int)_view.Y.Capacity));
        public Plane UPlane => new(_view.U.Data, checked((int)_view.U.Capacity));
        public Plane VPlane => new(_view.V.Data, checked((int)_view.V.Capacity));
        private static bool Valid(in AvcH264Decoder.NativePlane p, int width, int height) =>
            p.Data != 0 && p.Width == width && p.Height == height && p.Stride >= p.Width && p.Stride <= int.MaxValue &&
            p.Capacity <= int.MaxValue && p.Capacity >= (ulong)(p.Height - 1) * p.Stride + p.Width;
        internal bool Attach(in AvcH264Decoder.View view, uint token)
        {
            if (Disposed || view.Abi != 1 || view.Size != 120 || view.Format != 1 || view.Progressive != 1 || view.Token != token ||
                !Valid(in view.Y, Width, Height) || !Valid(in view.U, UvWidth, UvHeight) || !Valid(in view.V, UvWidth, UvHeight) || view.U.Stride != view.V.Stride) return false;
            _view = view; return true;
        }
        internal void Detach() => _view = default;
        public void Dispose() { Detach(); Disposed = true; }
    }
}
