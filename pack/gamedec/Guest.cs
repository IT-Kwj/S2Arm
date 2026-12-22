// 客体执行环境：游戏 main 映像在 Ryujinx 的 ARMeilleure（compat/tree/src/ARMeilleure，MIT）里按 AArch64 执行，x86-64（Windows 出包机）与 arm64（Mac）都能跑。
// 只跑自包含的游戏函数（解码器 / GLSLC 编译器）：不起 HLE 内核、不进 nnMain。地址空间（客体虚拟地址）：
//   映像（各模块代码 / 只读 / 数据 + bss，第一个模块在 IMG，其余依次往后按 1 MB 对齐摆，重定位按各自基址做）、
//   桩页 STUB（每个宿主实现的函数一对「svc #序号; ret」，0 号保留；页末是调度循环）、
//   栈 STACK、线程局部区 TLS（TPIDRRO_EL0 指它，清零；SDK 的 errno 在 TLS+0x1d8）、堆 HEAP（导入的 malloc 等在这里分配）。
// 解码器模式（只装 main）：导入函数只实现解码路径真会调到的那几个 C 运行时函数，堆线性分配、每次调用后按调用前的位置收回。
// 多模块模式（GLSLC，Program.cs GlslcTool）：按游戏真实的装载顺序（main、subsdk*、sdk）装，符号按这个顺序在各模块的全局符号里找（同动态链接器，先装的先中），
//   host 里列的名字一律接到宿主实现（分配、互斥、文件、打印……，见 GlslcTool），其余跑游戏模块里的真代码；分配器真回收（free 进按块大小分的空闲表）。
// 调到没有实现、哪个模块也没定义的函数就停下、报出名字，不猜返回值。
using ARMeilleure.Memory;
using Ryujinx.Cpu;
using Ryujinx.Cpu.Jit;
using Ryujinx.Memory;
using System;
using System.Collections.Generic;

namespace S2Arm.GameDec
{
    sealed class Guest : IDisposable
    {
        public const ulong Img = 0x0800_0000, Stub = 0x7000_0000, StubSize = 0x8_0000, Stack = 0x7100_0000, StackSize = 8 << 20, Tls = 0x7200_0000, TlsSize = 0x1_0000, Heap = 0x1_0000_0000;
        readonly MemoryBlock _backing;
        readonly MemoryManager _mm;
        readonly ICpuContext _cpu;
        readonly ulong _heapSize;
        readonly ulong _heapPa;   // 客体堆在后备内存里的起点（模块映像 + 桩页 + 栈 + TLS 之后）
        ulong _heapCommitted;     // 客体堆已提交的字节数（从 _heapPa 起）：用到才提交，见 Grow
        const ulong CommitStep = 64 << 20;
        readonly List<string> _imports = new() { "<返回>" };
        readonly Dictionary<string, int> _idx = new(StringComparer.Ordinal);
        readonly HashSet<ulong> _sites = new();   // 模块里被原地改成 svc #i 的入口（接管的分配函数）：这里的 svc 也是宿主函数，不是系统调用
        readonly string[] _names; readonly ulong[] _sizes;
        public readonly ulong[] Bases;   // 各模块装载基址（第 0 个 = IMG）
        public readonly Dictionary<string, Action<IExecutionContext>> Host = new(StringComparer.Ordinal);   // 宿主实现（多模块模式由调用方填）；先查它，再查下面 OnSvc 里的 C 运行时实现
        readonly bool _realFree;
        readonly IReadOnlyList<(string Name, Nso M)> _mods;
        readonly ICollection<string> _forward;
        readonly Dictionary<ulong, Stack<ulong>> _freeList = new();
        ulong _brk = Heap, _ret;
        readonly ulong _loop = Stub + StubSize - 16;   // 调度循环：svc #0（交回上次结果、取下一个调用）; blr x16; b 回到 svc #0; ret（收尾跳板）
        string? _fault;
        bool _started;
        volatile bool _quit;
        (ulong Fn, ulong[] Args) _job;
        System.Threading.Thread? _worker;
        readonly System.Threading.SemaphoreSlim _go = new(0), _done = new(0);
        public bool Trace;

        public Guest(Nso m, ulong heapSize) : this(new[] { ("main", m) }, heapSize) { }

        // mods：按装载顺序（符号解析顺序）；host：接到宿主实现的符号名（为 null = 解码器模式：只有未定义的导入走桩，定义了的符号用模块自己的）
        // forward：host 里「可以转回游戏真实现」的名字——桩是 svc #i; br x16，宿主实现先把 x16 摆成返回跳板（= 宿主做完、直接返回），
        //   要交给游戏自己的实现时把 x16 改成 Real(名字)（参数寄存器与 x30 原样，等于尾调）
        public Guest(IReadOnlyList<(string Name, Nso M)> mods, ulong heapSize, ICollection<string>? host = null, ICollection<string>? forward = null)
        {
            _heapSize = heapSize; _realFree = host != null; _mods = mods; _forward = forward ?? Array.Empty<string>();
            int n = mods.Count; Bases = new ulong[n]; _names = new string[n]; _sizes = new ulong[n];
            ulong va = Img, imgTotal = 0;
            for (int k = 0; k < n; k++)
            {
                _names[k] = mods[k].Name; _sizes[k] = (ulong)mods[k].M.Image.Length; Bases[k] = va;
                va = (va + _sizes[k] + 0xF_FFFF) & ~0xF_FFFFul; imgTotal += _sizes[k];
                if (va > Stub) throw new InvalidOperationException("模块映像太大，摆不进桩页之前的地址空间");
            }
            ulong total = imgTotal + StubSize + StackSize + TlsSize + heapSize;
            // 后备内存只保留不提交（12-21）：缺省标志在 Windows 上是 MEM_RESERVE|MEM_COMMIT，客体堆 1 GiB（解码）/ 2 GiB（GLSLC）整块记进系统提交量，
            //   Mac / Linux 是用到才有物理页。出包机上一单多个实例并跑，整块提交吃光系统可用提交，同机别的进程 MemoryError。
            //   现在模块映像 / 桩页 / 栈 / TLS 这一小段开头就提交，客体堆随分配（Alloc 顶 _brk）按 64 MB 一步提交，三个平台一样
            _backing = new MemoryBlock(total, MemoryAllocationFlags.Reserve);
            _heapPa = total - heapSize;
            CommitRange(0, _heapPa);
            // 软件页表按地址空间大小一次建好（每 4 KB 页 8 字节）：原先给 2^39 → 页表 1 GiB，Windows 上同样整块提交。
            //   客体只用到 Heap + 堆大小以下（模块、桩页、栈、TLS 都在 4 GiB 以下），取盖住它的最小 2 的幂：堆 1–2 GiB 时 2^33，页表 16 MB
            ulong asSize = 1ul << 32; while (asSize < Heap + heapSize) asSize <<= 1;
            _mm = new MemoryManager(_backing, asSize);
            ulong pa = 0;
            var maps = new List<(ulong, ulong)>();
            for (int k = 0; k < n; k++) maps.Add((Bases[k], _sizes[k]));
            maps.AddRange(new[] { (Stub, StubSize), (Stack, (ulong)StackSize), (Tls, TlsSize), (Heap, heapSize) });
            foreach (var (at, size) in maps) { _mm.Map(at, pa, size, MemoryMapFlags.None); pa += size; }
            var images = new byte[n][];
            for (int k = 0; k < n; k++)
            {
                var m = mods[k].M; var image = images[k] = (byte[])m.Image.Clone(); ulong b = Bases[k];
                foreach (var r in m.Relocs)
                {
                    ulong v;
                    if (r.Type == Nso.R_RELATIVE) v = b + (ulong)r.Addend;
                    else if (host != null && host.Contains(r.Sym)) v = StubOf(r.Sym) + (ulong)r.Addend;   // 接到宿主实现（定义了也接：同先装的模块抢先定义）
                    else if (host != null && Find(mods, r.Sym) is ulong at) v = at + (ulong)r.Addend;     // 多模块：按装载顺序找第一个定义它的模块
                    else if (r.Defined) v = b + r.Value + (ulong)r.Addend;
                    else v = StubOf(r.Sym) + (ulong)r.Addend;
                    BitConverter.TryWriteBytes(image.AsSpan((int)r.Off, 8), v);
                }
            }
            // 模块自己定义并按名导出的 C 运行时分配函数（勇者斗恶龙 XI S：malloc / free / calloc / realloc / aligned_alloc 都在 main 里）也接到本工具的堆：
            //   游戏的分配器要 SDK 初始化（nn::init）后才建好，没建好 malloc 直接回空——LZ5_decompress_safe 头一件事 malloc(512 KB)，回空就返回 -1、一个导入都不调。
            //   Mac 宿主是等 SDK 初始化完再调解码器；这里不起 SDK，入口原地改成 svc #i; ret，走与导入同名函数同一套实现（模块内部直接 bl 过去的调用也接住）
            for (int k = 0; k < n; k++)
                foreach (var name in Taken)
                    if (mods[k].M.Exports.TryGetValue(name, out ulong at))
                    {
                        int i = Index(name);
                        BitConverter.TryWriteBytes(images[k].AsSpan((int)at, 4), 0xD4000001u | (uint)i << 5);   // svc #i
                        BitConverter.TryWriteBytes(images[k].AsSpan((int)at + 4, 4), 0xD65F03C0u);             // ret
                        _sites.Add(Bases[k] + at);
                        TakenAt.Add(k == 0 && n == 1 ? name : $"{_names[k]}:{name}");
                    }
            for (int k = 0; k < n; k++) _mm.Write(Bases[k], images[k]);
            var stubs = new byte[StubSize];
            for (int i = 1; i < _imports.Count; i++) StubWrite(stubs, i, _forward.Contains(_imports[i]));
            int L = (int)(_loop - Stub);
            BitConverter.TryWriteBytes(stubs.AsSpan(L), 0xD4000001u);          // svc #0
            BitConverter.TryWriteBytes(stubs.AsSpan(L + 4), 0xD63F0200u);      // blr x16
            BitConverter.TryWriteBytes(stubs.AsSpan(L + 8), 0x17FFFFFEu);      // b 回到 svc #0
            BitConverter.TryWriteBytes(stubs.AsSpan(L + 12), 0xD65F03C0u);     // ret（收尾跳板）
            _mm.Write(Stub, stubs);
            _cpu = new JitEngine(new TickSource(19_200_000)).CreateCpuContext(_mm, true);
        }

        static ulong? Find(IReadOnlyList<(string Name, Nso M)> mods, string sym)
        {
            ulong b = Img;
            foreach (var (_, m) in mods)
            {
                if (m.Globals.TryGetValue(sym, out ulong v)) return b + v;
                b = (b + (ulong)m.Image.Length + 0xF_FFFF) & ~0xF_FFFFul;
            }
            return null;
        }
        int Index(string name)
        {
            if (_idx.TryGetValue(name, out int i)) return i;
            i = _imports.Count; _idx[name] = i; _imports.Add(name);
            if ((ulong)i * 8 + 8 > StubSize - 16) throw new InvalidOperationException("宿主函数多于桩页能放的个数");
            return i;
        }
        ulong StubOf(string name) => Stub + (ulong)Index(name) * 8;
        static void StubWrite(Span<byte> page, int i, bool fwd = false)
        {
            BitConverter.TryWriteBytes(page[(i * 8)..], 0xD4000001u | (uint)i << 5);           // svc #i
            BitConverter.TryWriteBytes(page[(i * 8 + 4)..], fwd ? 0xD61F0200u : 0xD65F03C0u);  // br x16（可转回游戏实现）/ ret
        }
        // 游戏模块里这个名字的真实现（按装载顺序第一个定义它的模块），没有 → 0
        public ulong Real(string name) => Find(_mods, name) ?? 0;
        public ulong RetPad => _loop + 12;
        // 宿主函数的客体地址（给客体当回调用，例如 glslcSetAllocator 的三个分配回调）：没有就现加一个桩
        public ulong HostFn(string name)
        {
            bool fresh = !_idx.ContainsKey(name); int i = Index(name);
            if (fresh) { var t = new byte[(i + 1) * 8]; StubWrite(t, i); _mm.Write(Stub + (ulong)i * 8, t.AsSpan(i * 8, 8)); }
            return Stub + (ulong)i * 8;
        }
        // 客体地址 → 「模块+偏移」（报错用）
        public string Where(ulong a)
        {
            for (int k = 0; k < Bases.Length; k++) if (a >= Bases[k] && a < Bases[k] + _sizes[k]) return $"{_names[k]}+{a - Bases[k]:x}";
            return $"{a:x}";
        }

        public int Imports => _imports.Count - 1;
        static readonly string[] Taken = { "malloc", "free", "calloc", "realloc", "aligned_alloc", "memalign", "_Znwm", "_Znam", "_ZdlPv", "_ZdaPv", "_ZdlPvm", "_ZdaPvm" };
        public static readonly string[] AllocNames = { "malloc", "free", "calloc", "realloc", "aligned_alloc", "memalign", "_Znwm", "_Znam", "_ZdlPv", "_ZdaPv", "_ZdlPvm", "_ZdaPvm",
            "_ZnwmRKSt9nothrow_t", "_ZnamRKSt9nothrow_t", "_ZdlPvRKSt9nothrow_t", "_ZdaPvRKSt9nothrow_t", "_ZnwmSt11align_val_t", "_ZnamSt11align_val_t", "_ZdlPvSt11align_val_t", "_ZdaPvSt11align_val_t" };
        public readonly List<string> TakenAt = new();   // main 里被接管的分配函数（导出名）
        public void Write(ulong va, ReadOnlySpan<byte> data) => _mm.Write(va, data);
        public void Read(ulong va, Span<byte> data) => _mm.Read(va, data);
        public uint ReadU32(ulong va) { var t = new byte[4]; _mm.Read(va, t); return BitConverter.ToUInt32(t, 0); }
        public ulong ReadU64(ulong va) { var t = new byte[8]; _mm.Read(va, t); return BitConverter.ToUInt64(t, 0); }
        public string ReadCString(ulong va, int max) { var t = new List<byte>(); var c = new byte[1]; for (int i = 0; i < max; i++) { _mm.Read(va + (ulong)i, c); if (c[0] == 0) break; t.Add(c[0]); } return System.Text.Encoding.UTF8.GetString(t.ToArray()); }
        public ulong Mark => _brk;
        public void Release(ulong mark) => _brk = mark;
        // 多模块模式的分配：块前 16 字节记 {块类大小, 块起点}；块类 = 2 的幂（≥ 32），大于 1 MB 的按 64 KB 取整；free 进该块类的空闲表，下次同类先复用。
        //   分配器只决定东西放在哪，不改编译器输出字节（同 runtime/src/glslc_tool.c 换成宿主分配器的道理）；复用的块不清零（calloc 自己清）
        public ulong Malloc(ulong n, ulong align = 16)
        {
            if (!_realFree) return Alloc(Math.Max(n, 1), Math.Max(align, 16));
            align = Math.Max(align, 16); ulong need = Math.Max(n, 1) + align + 16, cls;
            if (need <= 1 << 20) { cls = 32; while (cls < need) cls <<= 1; } else cls = (need + 0xFFFF) & ~0xFFFFul;
            ulong raw = _freeList.TryGetValue(cls, out var st) && st.Count > 0 ? st.Pop() : Alloc(cls, 16);
            ulong p = (raw + 16 + align - 1) & ~(align - 1);
            var h = new byte[16]; BitConverter.TryWriteBytes(h.AsSpan(0), cls); BitConverter.TryWriteBytes(h.AsSpan(8), raw); _mm.Write(p - 16, h);
            return p;
        }
        (ulong Cls, ulong Raw) Head(ulong p) { var h = new byte[16]; _mm.Read(p - 16, h); return (BitConverter.ToUInt64(h, 0), BitConverter.ToUInt64(h, 8)); }
        public void Free(ulong p)
        {
            if (!_realFree || p == 0) return;
            var (cls, raw) = Head(p);
            if (raw < Heap || raw + cls > _brk || p <= raw || p > raw + cls) throw new InvalidOperationException($"free({p:x})：不是本工具分配的块");
            if (!_freeList.TryGetValue(cls, out var st)) _freeList[cls] = st = new Stack<ulong>();
            st.Push(raw);
        }
        public ulong Realloc(ulong p, ulong n)
        {
            if (!_realFree) { ulong q0 = Alloc(Math.Max(n, 1)); if (p != 0) Copy(q0, p, Math.Min(n, _brk - p)); return q0; }
            if (p == 0) return Malloc(n);
            var (cls, raw) = Head(p); ulong usable = raw + cls - p;
            if (n <= usable) return p;
            ulong q = Malloc(n); Copy(q, p, Math.Min(n, usable)); Free(p); return q;
        }
        public ulong Alloc(ulong n, ulong align = 16)
        {
            ulong a = (_brk + align - 1) & ~(align - 1);
            if (a + n > Heap + _heapSize) throw new OutOfMemoryException($"客体堆不够：要 {n} 字节，已用 {_brk - Heap} / {_heapSize}");
            Grow(a + n - Heap);
            _brk = a + n; return a;
        }

        // 客体堆用到 used 字节：没提交到的按 64 MB 一步补提交（不超过堆大小）。Release 退回的不撤提交，下次分配直接复用
        void Grow(ulong used)
        {
            if (used <= _heapCommitted) return;
            ulong want = Math.Min(_heapSize, (used + CommitStep - 1) / CommitStep * CommitStep);
            try { CommitRange(_heapPa + _heapCommitted, want - _heapCommitted); }
            catch (SystemException e) when (e is not OutOfMemoryException)
            {
                throw new OutOfMemoryException($"系统可用内存（提交量）不够：客体堆要提交到 {want >> 20} MB，已提交 {_heapCommitted >> 20} MB（{e.Message}）");
            }
            _heapCommitted = want;
        }

        // 按本机页大小外扩到整页再提交（重叠已提交的页无妨）
        void CommitRange(ulong off, ulong size)
        {
            if (size == 0) return;
            ulong pg = (ulong)Environment.SystemPageSize, lo = off & ~(pg - 1), hi = Math.Min(_backing.Size, (off + size + pg - 1) & ~(pg - 1));
            _backing.Commit(lo, hi - lo);
        }

        // 调客体函数 fn（AAPCS64：前 8 个整数参数走 x0–x7，其余每个 8 字节依次放栈上）→ x0。
        //   ARMeilleure 的翻译器在最后一个执行线程退出时整体收掉，不能每次调用进出一次 Execute：常驻一个执行线程停在调度循环（桩页末尾）里，
        //   每到 svc #0 交回上一次的 x0、取下一个调用摆好参数（x16 = 入口），blr 过去；出错时（未实现的导入、未定义指令）把这次调用判失败、线程照常回到循环
        public ulong Call(ulong fn, params ulong[] args)
        {
            if (_worker == null)
            {
                _worker = new System.Threading.Thread(() =>
                {
                    var ctx = _cpu.CreateExecutionContext(new ExceptionCallbacks(null, OnBreak, null, OnSvc, OnUndefined));
                    ctx.TpidrroEl0 = (long)Tls; ctx.TpidrEl0 = (long)Tls; ctx.SetX(31, (Stack + StackSize - 0x100) & ~0xFul);
                    _cpu.Execute(ctx, _loop);
                }, 64 << 20) { IsBackground = true, Name = "gamedec 客体" };
                _worker.Start();
            }
            _fault = null; _job = (fn, args);
            _go.Release(); _done.Wait();
            if (_fault != null) throw new InvalidOperationException(_fault);
            return _ret;
        }

        void Dispatch(IExecutionContext ctx)   // svc #0：上一次调用返回到这里
        {
            if (_started) { _ret = ctx.GetX(0); _done.Release(); }
            _started = true;
            if (!_quit) _go.Wait();
            if (_quit) { ctx.StopRunning(); ctx.SetX(16, _loop + 12); return; }   // 收尾：停止运行，blr 到调度循环末的 ret 跳板，执行循环在下一个回跳处退出
            var (fn, args) = _job;
            int stackArgs = Math.Max(0, args.Length - 8);
            ulong sp = (Stack + StackSize - 0x100 - (ulong)stackArgs * 8) & ~0xFul;
            for (int i = 0; i < args.Length; i++)
                if (i < 8) ctx.SetX(i, args[i]);
                else _mm.Write(sp + (ulong)(i - 8) * 8, BitConverter.GetBytes(args[i]));
            ctx.SetX(31, sp); ctx.SetX(16, fn);
        }

        // 出错：这次调用判失败（_fault），客体栈与寄存器重摆、跳回调度循环（x30 = 循环入口，桩里的 ret 回去）
        void Stop(IExecutionContext ctx, string why) { _fault ??= why; ctx.SetX(30, _loop); ctx.SetX(0, 0); }
        void OnBreak(IExecutionContext ctx, ulong address, int imm) => Fatal($"客体执行到断点 brk #{imm}（{Where(address)}）");
        void OnUndefined(IExecutionContext ctx, ulong address, int opcode) => Fatal($"客体执行到未定义指令 {opcode:x8}（{Where(address)}）");
        bool _wedged;   // 执行线程停在 Fatal 里了：收尾不再等它（#854）
        void Fatal(string why) { _fault ??= why; _wedged = true; _done.Release(); System.Threading.Thread.Sleep(System.Threading.Timeout.Infinite); }   // 断点 / 未定义指令后没法安全接着跑：交回失败，执行线程就此停住

        void OnSvc(IExecutionContext ctx, ulong address, int imm)
        {
            bool stub = address >= Stub && address < Stub + StubSize;
            if (imm == 0 && stub) { Dispatch(ctx); return; }   // 调度循环
            if (!stub && !_sites.Contains(address) || imm == 0 || imm >= _imports.Count) { Stop(ctx, $"客体执行了 svc #{imm:x}（{Where(address)}）：游戏代码在调系统服务，本工具不起系统服务"); return; }
            string name = _imports[imm];
            if (Trace) Console.Error.WriteLine($"  导入 {name}(x0={ctx.GetX(0):x}, x1={ctx.GetX(1):x}, x2={ctx.GetX(2):x}) 自 x30={Where(ctx.GetX(30))}");
            ulong a0 = ctx.GetX(0), a1 = ctx.GetX(1), a2 = ctx.GetX(2);
            try
            {
                if (Host.TryGetValue(name, out var h)) { if (_forward.Contains(name)) ctx.SetX(16, RetPad); h(ctx); return; }
                switch (name)
                {
                    case "memcpy": case "memmove": Copy(a0, a1, a2); break;   // x0 原样返回
                    case "memset": Fill(a0, (byte)a1, a2); break;
                    case "memcmp": ctx.SetX(0, (ulong)(long)Compare(a0, a1, a2)); break;
                    case "strlen": ctx.SetX(0, Strlen(a0)); break;
                    case "fputs": Log(a0); ctx.SetX(0, 0); break;   // 解码器判输入损坏时经它打日志（流指针不解引用），之后照常返回失败：原先当未实现导入、整个服务退出，后面的请求全失败（12-21 一款大型体育游戏的数据卷）
                    case "malloc": case "_Znwm": case "_Znam": case "_ZnwmRKSt9nothrow_t": case "_ZnamRKSt9nothrow_t": ctx.SetX(0, Malloc(a0)); break;
                    case "_ZnwmSt11align_val_t": case "_ZnamSt11align_val_t": ctx.SetX(0, Malloc(a0, a1)); break;
                    case "calloc": { ulong n = Math.Max(a0 * a1, 1); ulong p = Malloc(n); Fill(p, 0, n); ctx.SetX(0, p); break; }
                    case "aligned_alloc": case "memalign": ctx.SetX(0, Malloc(a1, a0)); break;
                    case "realloc": ctx.SetX(0, Realloc(a0, a1)); break;
                    case "free": case "_ZdlPv": case "_ZdaPv": case "_ZdlPvm": case "_ZdaPvm": case "_ZdlPvRKSt9nothrow_t": case "_ZdaPvRKSt9nothrow_t":
                    case "_ZdlPvSt11align_val_t": case "_ZdaPvSt11align_val_t": Free(a0); break;   // 解码器模式：线性堆，调用结束整体收回（Free 不动）
                    default: Stop(ctx, $"调到了未实现的导入函数 {name}（自 {Where(ctx.GetX(30))}；装的模块里都没定义，本工具也没实现）"); break;
                }
            }
            catch (Exception e) { Stop(ctx, $"导入函数 {name} 出错：{e.Message}"); }
        }

        void Copy(ulong dst, ulong src, ulong n) { if (n == 0) return; var t = new byte[n]; _mm.Read(src, t); _mm.Write(dst, t); }
        void Fill(ulong dst, byte v, ulong n) { if (n == 0) return; var t = new byte[n]; if (v != 0) Array.Fill(t, v); _mm.Write(dst, t); }
        int Compare(ulong a, ulong b, ulong n) { var x = new byte[n]; var y = new byte[n]; _mm.Read(a, x); _mm.Read(b, y); return x.AsSpan().SequenceCompareTo(y); }
        int _logs;   // 客体经 fputs 打的日志：前 8 条转到标准错误（看得到解码器为什么判失败），之后不刷屏
        void Log(ulong s) { if (_logs++ >= 8) return; var b = new byte[Math.Min(Strlen(s), 300)]; _mm.Read(s, b); Console.Error.WriteLine("  客体日志：" + System.Text.Encoding.UTF8.GetString(b).TrimEnd()); }
        ulong Strlen(ulong a) { ulong n = 0; var c = new byte[1]; for (; ; n++) { _mm.Read(a + n, c); if (c[0] == 0) return n; } }

        // 收尾：让常驻执行线程退出执行循环（Execute 返回、翻译器执行线程计数归零才收后台翻译线程），再释放翻译器与后备内存。
        //   不收的话 Windows 上进程解完不退（11-05 Windows 出包机：LZ5 对照 0.8 秒解完，进程挂到被杀；后台线程停在客体里，翻译器的线程还在）
        public void Dispose()
        {
            if (_worker == null || _wedged) return;   // 停住的执行线程等不回来：不白等 10 秒，翻译器交给进程退出（Program.Main 出错即 Environment.Exit）
            _quit = true; _go.Release();
            if (!_worker.Join(10_000)) return;   // 客体卡在别处退不出来：不释放仍在用的翻译器，交给进程退出
            _cpu.Dispose(); _backing.Dispose();
        }
    }
}
