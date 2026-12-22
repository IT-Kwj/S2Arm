#!/usr/bin/env python3
# 无进展看门狗（10-30 维护者 / 维护者「出包管线深修」①：固定墙钟超时把满载下的正常慢当挂死杀掉——今天实验单 20 张 0 绿，
#   抽取 timeout 900 杀 5 单、直连库 timeout 7200 杀 2 单；一款第一方动作冒险游戏同一步平时 443 秒，只有 2 倍余量）：
#   nostall.py [--watch <目录或文件>]… <无进展秒> -- <命令…>
#   每 S2A_NOSTALL_POLL（缺省 30）秒看一次「有没有进展」，下面任一成立都算；连续 <无进展秒> 一条都不成立才判挂死：
#     ① 被盯的路径有新写入：--watch 给的目录（目录自身与前几项子目录的修改时间——新建 / 改名 / 删除都会动它；不列全目录）
#        和文件，以及本命令的标准输出 / 标准错误（调用方重定向到日志文件时，日志在长就是在干活）
#     ② 命令及其全部子孙进程的 CPU 时间合计在涨
#     ③ 进程树里有编译子进程活着（xcrun / metal / metallib / clang / air-* / spirv-* / glslc …）
#     ④ 树里任一进程的磁盘读 / 写字节数在涨（macOS：libproc proc_pid_rusage 的 ri_diskio_bytesread / byteswritten；Linux：/proc/<pid>/io 的 read_bytes / write_bytes；
#        Windows：GetProcessIoCounters 的读 / 写 / 其他传输字节 + GetProcessMemoryInfo 的缺页次数（#680：原先 Windows 取不到、只看 ①②③，
#        11 GB 内存的笔记本上直连库「两张表收尾」等换页 615 秒、CPU 几乎不涨也不出声，被当挂死停掉，10 小时出包白跑）；取不到就只看 ①②③）
#   ④ 的来由（11-04 巫师3 c1104_w3astc 抽取被误杀：本机负载 100–200、多个出包同读工作盘，两个工作进程整 600 秒停在 mmap 切片的缺页读上，
#     缺页等盘几乎不涨 CPU、也还没写输出，旧版判挂死）。实测 mmap 缺页读计入 ri_diskio_bytesread（一款第一方游戏网球 xci 随机页读 5 秒：+452 MB，ri_pageins +26766）
#   ③ 的来由（10-31 mhrise-formal-f285 02:03 被误杀、01007EF00011E000 rc=124 同类）：Metal 编译真正在算的是系统的 MTLCompilerService，
#     它由 launchd 起、不在本进程树里；树里的 xcrun / metal 只在等它，树内 CPU 不涨，旧版只看 ②，把正在编库的出库判成挂死。
#   「在动」不等于「在前进」（#1560：玩家出包最后一批两个 metal 进程卡了三个半小时——编译子进程一直活着、CPU 一直在涨，②③ 每轮都算进展，看门狗永远不判）：
#     ②③④ 只说明进程在忙，只有 ① 说明产出在前进。所以另设产出上限：连续 <无进展秒> × OUT_X 秒 ① 一次都没成立（被盯路径、日志、出包进度文件都没有新写入），
#     不管 ②③④ 怎样都判挂死。出包进度文件 = 环境变量 S2A_PROGRESS 指的那份（dsh_batch 每编完一批写一行，不写心跳），设了就自动盯上
#   出包进度另算（12-19 #3323：鸿蒙 Pura X 抽取一个 13.6 GB 的文件在换页里转了半小时以上，CPU / 读盘一直在涨，600 秒那道永远不判，
#     只剩 3600 秒产出上限，玩家等不到就只看到「卡住不报错」）：进度行（tools/progress.py / progress.sh）只在计数前进时才写，是「在前进」的直接证据。
#     本命令一律拿一份自己的进度文件（子进程的 S2A_PROGRESS 指向它），每 RELAY 秒把新写的整行转抄进调用方的进度文件（界面照常看得到）。
#     命令最后一行进度的计数还没满（已完成 < 总数，它说过后面还有）时，连续 <无进展秒> 它自己的进度一行都没新写，就不管 CPU / 读盘 / 编译子进程，判卡死，
#     红行写明最后一行停在哪（阶段、第几个 / 共几个）。只认自己那份：调用方的进度文件同一作业里别的步骤（并行的另一路抽取）也在写，混在一起会互相遮掩。
#     从没写过进度行、或最后一行已计满（之后的收尾多长没有协议可依）的命令照旧（②③④ + 产出上限）
#   判挂死：打一行「【红】无进展看门狗：…」到标准错误、TERM 整棵树、10 秒后 KILL，退出 124（同 timeout，调用方按超时归类）。
#   停之前先给树里每个进程抓 1 秒原生调用栈（/usr/bin/sample，各进程同时抓；Linux 没有 sample，记 /proc/<pid>/stack 内核栈 + 状态行），写进第一个被盯目录下的 nostall_stacks.<命令进程号>.log，红行写明路径
#   （11-02 无主之地3 S2Arm 抽取 600 秒无进展被停、CPU 停在 17.2 秒，只剩一行红：看不出是哪个进程停在管道读、信号量还是锁上；
#    抽取失败现场按 *.log 留进 .failed，这份栈跟着留下）。没有被盯目录就不抓
#   命令自己退出就原样交它的退出码。收到 TERM / INT 转给整棵树。不另开进程组（外层按进程组 / 进程树停出包时连同命令一起停，不留孤儿）
#   Windows（12-21）：命令经 pack/jobs/winproc.popen 起——先挂起、放进本进程私有的作业对象（KILL_ON_JOB_CLOSE）再放行。外层对本进程 TerminateProcess
#     （Popen.terminate / 任务管理器 / 外层作业收尾）不走上面的信号转发，原先命令那棵树整棵变孤儿：graphics/tools/direct/extract.py 直连抽取失败后停后台 S2Arm 抽取，
#     死的只有本进程，nxsh_extract + 7 个 gamedec 在出包已收尾后照跑、占着内存和工作盘（12-21 Windows 出包机一单留下 13.8 GB、把同机门禁挤停）。
#     现在本进程一退（不论怎么退），系统关掉作业句柄、整棵树随之结束。代价：树里故意脱离出去的后台进程（direct_lib.py rm_bg 后台删目录）也随本进程结束，
#     没删完的目录由下次出库清（启动器作业层的整任务作业对象本就如此）。Mac / Linux 不变
#   <无进展秒> 由调用方给（缺省口径：S2A_NOSTALL_S，出包链各处统一 600）
import atexit, ctypes, os, re, signal, stat, subprocess, sys, tempfile, time

COMPILER = re.compile(r'^(xcrun|metal[-\w.]*|metallib|air[-\w.]*|clang(\+\+)?(-\d+)?|spirv-[-\w.]+|glslc|glslangValidator|dxc)$')
EARLY_MAX = 3   # 先抓栈（不停）：产出连续 <无进展秒> 不动就抓一次，每段停顿一次、一次运行至多这么多份（见 main）
RELAY = 1.0   # 进度转抄间隔（秒）：界面上的进度最多晚这么久
OUT_X = 6   # 产出上限 = <无进展秒> × OUT_X（出包链缺省 600 → 3600 秒）：正常最慢的一步（满载换页、缺页读）也在几百秒内写出东西
PEEK, DEPTH = 64, 3   # 被盯目录只看自身与前 PEEK 项里的子目录（至多 DEPTH 层），不列全目录（10-31 符文工房5：一层平铺 26.9 万个文件，全量列一次 36 秒以上、卡在 IO 等待）

WIN = sys.platform == 'win32'

def winproc():   # Windows 起命令用的作业对象封装（pack/jobs/winproc.py，同启动器作业层一份）：按文件路径装，不依赖 pack 包在 sys.path 上
    import importlib.util
    spec = importlib.util.spec_from_file_location('s2a_winproc_nostall', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'pack', 'jobs', 'winproc.py'))
    m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    return m

def win_procs():   # Windows（#1100 W6）：没有 ps；Toolhelp 快照取 进程号 / 父进程号 / 映像名，GetProcessTimes 取 CPU（内核 + 用户）→ [(pid, ppid, 秒, 名)]
    import ctypes
    from ctypes import wintypes as w
    class PE(ctypes.Structure):
        _fields_ = [('dwSize', w.DWORD), ('cntUsage', w.DWORD), ('th32ProcessID', w.DWORD), ('th32DefaultHeapID', ctypes.c_size_t), ('th32ModuleID', w.DWORD),
                    ('cntThreads', w.DWORD), ('th32ParentProcessID', w.DWORD), ('pcPriClassBase', ctypes.c_long), ('dwFlags', w.DWORD), ('szExeFile', ctypes.c_wchar * 260)]
    k = ctypes.windll.kernel32
    # 句柄是指针宽度：参数类型都要声明，否则 ctypes 按 C int 传（D-TW4Z：快照失败回 INVALID_HANDLE_VALUE，Python 里是 2**64-1，
    #   传给 Process32FirstW 报 OverflowError 冒上去打断了出包）。快照失败照 OSError 报，调用方（进度采样）按「读不到」处理
    k.CreateToolhelp32Snapshot.restype = w.HANDLE; k.CreateToolhelp32Snapshot.argtypes = [w.DWORD, w.DWORD]
    k.Process32FirstW.argtypes = k.Process32NextW.argtypes = [w.HANDLE, ctypes.POINTER(PE)]; k.Process32FirstW.restype = k.Process32NextW.restype = w.BOOL
    k.OpenProcess.restype = w.HANDLE; k.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
    k.GetProcessTimes.argtypes = [w.HANDLE] + [ctypes.POINTER(w.FILETIME)] * 4; k.GetProcessTimes.restype = w.BOOL
    k.CloseHandle.argtypes = [w.HANDLE]; k.CloseHandle.restype = w.BOOL
    snap = k.CreateToolhelp32Snapshot(2, 0); out = []; e = PE(); e.dwSize = ctypes.sizeof(PE)
    if not snap or snap == ctypes.c_void_p(-1).value:   # INVALID_HANDLE_VALUE
        raise OSError(ctypes.GetLastError(), "CreateToolhelp32Snapshot 失败")  # 非玩家句
    ok = k.Process32FirstW(snap, ctypes.byref(e))
    while ok:
        s = 0.0; h = k.OpenProcess(0x1000, False, e.th32ProcessID)   # PROCESS_QUERY_LIMITED_INFORMATION
        if h:
            ft = [w.FILETIME() for _ in range(4)]
            if k.GetProcessTimes(h, *[ctypes.byref(x) for x in ft]): s = sum((x.dwHighDateTime << 32 | x.dwLowDateTime) for x in ft[2:]) / 1e7
            k.CloseHandle(h)
        n = e.szExeFile; out.append((e.th32ProcessID, e.th32ParentProcessID, s, n[:-4] if n.lower().endswith('.exe') else n))
        ok = k.Process32NextW(snap, ctypes.byref(e))
    k.CloseHandle(snap)
    return out

def win_fd_path(fd):
    """Windows：文件描述符 → 它打开的文件路径（GetFinalPathNameByHandleW）；取不到 → None"""
    import msvcrt
    from ctypes import wintypes as w
    buf = ctypes.create_unicode_buffer(32768)
    n = ctypes.windll.kernel32.GetFinalPathNameByHandleW(w.HANDLE(msvcrt.get_osfhandle(fd)), buf, len(buf), 0)
    if not n or n >= len(buf): return None
    p = buf.value
    return p[4:] if p.startswith('\\\\?\\') else p

def tree(root):   # → {pid: (CPU 秒, 命令名)}，root 和它的全部子孙（ps 的 TIME 列：[[dd-]hh:]mm:ss.ss）
    if WIN:
        kids, info = {}, {}
        for pid, pp, s, n in win_procs():
            if pid != pp: kids.setdefault(pp, []).append(pid)
            info[pid] = (s, n)
        out, todo = {}, [root]
        while todo:
            x = todo.pop()
            if x in out: continue
            out[x] = info.get(x, (0.0, '')); todo += kids.get(x, [])
        return out
    if os.path.isfile('/proc/self/stat'):   # Linux：ps 的 TIME 列只到整秒（procps），0.2 秒 CPU 读成 0；直接读 /proc/<pid>/stat 的 utime + stime（时钟滴答）
        return proc_tree(root)
    # errors='replace'：这里列的是全机进程，别的程序的中文名会被截在一个字的中间，严格解码会让看门狗自己崩、连带正在跑的命令判失败（12-13）
    r = subprocess.run(['ps', '-A', '-o', 'pid=,ppid=,time=,comm='], capture_output=True, encoding='utf-8', errors='replace')
    kids, info = {}, {}
    for ln in r.stdout.splitlines():
        f = ln.split(None, 3)
        if len(f) < 3: continue
        pid, pp = int(f[0]), int(f[1]); kids.setdefault(pp, []).append(pid)
        d, _, t = f[2].rpartition('-'); s = 0.0
        for x in t.split(':'): s = s * 60 + float(x)
        info[pid] = (s + (int(d) * 86400 if d else 0), os.path.basename(f[3]) if len(f) > 3 else '')
    out, todo = {}, [root]
    while todo:
        x = todo.pop(); out[x] = info.get(x, (0.0, '')); todo += kids.get(x, [])
    return out

def proc_tree(root):   # Linux 版 tree()：/proc/<pid>/stat 第 4 列 ppid、第 14 / 15 列 utime / stime（滴答，÷ SC_CLK_TCK 成秒）；命令名在括号里（可含空格）
    hz = os.sysconf('SC_CLK_TCK')
    kids, info = {}, {}
    for d in os.listdir('/proc'):
        if not d.isdigit(): continue
        try:
            with open(f'/proc/{d}/stat', encoding='utf-8', errors='replace') as f: st = f.read()   # 进程名内核只留 15 字节，中文名会被截断，同 tree()
        except OSError: continue
        a, b = st.find('('), st.rfind(')')
        rest = st[b + 2:].split()
        pid, pp = int(d), int(rest[1])
        kids.setdefault(pp, []).append(pid)
        info[pid] = ((int(rest[11]) + int(rest[12])) / hz, st[a + 1:b])
    out, todo = {}, [root]
    while todo:
        x = todo.pop(); out[x] = info.get(x, (0.0, '')); todo += kids.get(x, [])
    return out

class _RI(ctypes.Structure):   # struct rusage_info_v2（<sys/resource.h>，RUSAGE_INFO_V2 = 2）
    _fields_ = [('uuid', ctypes.c_uint8 * 16)] + [(n, ctypes.c_uint64) for n in (
        'user_time', 'system_time', 'pkg_idle_wkups', 'interrupt_wkups', 'pageins', 'wired_size', 'resident_size', 'phys_footprint',
        'proc_start_abstime', 'proc_exit_abstime', 'child_user_time', 'child_system_time', 'child_pkg_idle_wkups', 'child_interrupt_wkups',
        'child_pageins', 'child_elapsed_abstime', 'diskio_bytesread', 'diskio_byteswritten')]
try: _libproc = ctypes.CDLL('/usr/lib/libproc.dylib')
except OSError: _libproc = None

def _win_io(pid):
    """Windows 一个进程的「在干活」读数：IO_COUNTERS 的读 / 写 / 其他传输字节 + 缺页次数 × 4096（等换页的进程 CPU 不涨、也不一定走 ReadFile，
    但缺页次数一定涨）；打不开（已退出 / 无权限）→ None"""
    from ctypes import wintypes as w
    class IO(ctypes.Structure):
        _fields_ = [(n, ctypes.c_ulonglong) for n in ('ReadOps', 'WriteOps', 'OtherOps', 'ReadBytes', 'WriteBytes', 'OtherBytes')]
    class MEM(ctypes.Structure):
        _fields_ = [('cb', w.DWORD), ('PageFaultCount', w.DWORD)] + [(n, ctypes.c_size_t) for n in (
            'PeakWorkingSetSize', 'WorkingSetSize', 'QuotaPeakPagedPoolUsage', 'QuotaPagedPoolUsage', 'QuotaPeakNonPagedPoolUsage',
            'QuotaNonPagedPoolUsage', 'PagefileUsage', 'PeakPagefileUsage')]
    k = ctypes.windll.kernel32; k.OpenProcess.restype = w.HANDLE
    h = k.OpenProcess(0x1000, False, pid)   # PROCESS_QUERY_LIMITED_INFORMATION：两个读数都够用
    if not h: return None
    try:
        io, mem = IO(), MEM(); mem.cb = ctypes.sizeof(MEM)
        got = 0
        if k.GetProcessIoCounters(h, ctypes.byref(io)): got += io.ReadBytes + io.WriteBytes + io.OtherBytes
        if k.K32GetProcessMemoryInfo(h, ctypes.byref(mem), mem.cb): got += mem.PageFaultCount * 4096
        return got
    finally:
        k.CloseHandle(h)

def diskio(pids):   # → {pid: 磁盘读 + 写字节数}；取不到的进程（已退出、无权限、平台不支持）不出现
    out = {}
    for pid in pids:
        if WIN:
            v = _win_io(pid)
            if v is not None: out[pid] = v
            continue
        if _libproc:
            r = _RI()
            if _libproc.proc_pid_rusage(pid, 2, ctypes.byref(r)) == 0: out[pid] = r.diskio_bytesread + r.diskio_byteswritten
        else:
            try:
                with open(f'/proc/{pid}/io') as f: kv = dict(ln.split(':', 1) for ln in f if ':' in ln)
                out[pid] = int(kv['read_bytes']) + int(kv['write_bytes'])
            except (OSError, KeyError, ValueError): pass
    return out

def footprint(paths):   # 被盯路径的「写入指纹」：文件看大小与修改时间；目录看自身的修改时间与链接数（在其中新建 / 改名 / 删除都会改它们），
    #   再往下只看前 PEEK 项里的子目录（出库写进 <输出>/b-<链>/：输出目录本身项很少，b-<链> 是其中一项）。从不全量列目录、不逐个 stat 文件
    sig = []
    def walk(d, depth):
        try: st = os.stat(d)
        except OSError: sig.append((d, None)); return
        sig.append((d, st.st_mtime_ns, st.st_nlink))
        if depth >= DEPTH: return
        try:
            with os.scandir(d) as it:
                for k, e in enumerate(it):
                    if k >= PEEK: break
                    if e.is_dir(follow_symlinks=False): walk(e.path, depth + 1)
        except OSError: pass
    for p in paths:
        try: st = os.stat(p)
        except OSError: sig.append((p, None)); continue
        if stat.S_ISDIR(st.st_mode): walk(p, 0)
        else: sig.append((p, st.st_size, st.st_mtime_ns))
    return hash(tuple(sig))

def stacks(t, dest):
    """树里每个进程的原生调用栈（sample 报告里「Call graph」一段）→ dest；各进程同时抓 1 秒。→ 写成的路径，没写成 → None"""
    if WIN: return None   # Windows 没有 /usr/bin/sample
    if not os.path.exists('/usr/bin/sample'): return linux_stacks(t, dest)
    ps = {}
    for pid, (cpu, name) in t.items():
        try: ps[pid] = (cpu, name, subprocess.Popen(['/usr/bin/sample', str(pid), '1', '-mayDie'], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True))
        except OSError: pass
    out = []
    for pid, (cpu, name, q) in sorted(ps.items()):
        try: rep = q.communicate(timeout=30)[0]
        except subprocess.TimeoutExpired: q.kill(); rep = q.communicate()[0]
        a = rep.find('Call graph:'); b = rep.find('Total number in stack', a)
        out.append(f'== 进程 {pid}（{name}，CPU {cpu:.1f} 秒）\n' + (rep[a:b if b > 0 else None].rstrip() if a >= 0 else '（没抓到：进程已退出或 sample 失败）') + '\n')
    try:
        with open(dest, 'w') as f: f.write('\n'.join(out))
        return dest
    except OSError: return None

def linux_stacks(t, dest):
    """Linux 没有 sample：每个进程记内核栈（/proc/<pid>/stack，要 root；读不到退回 wchan 一行）+ 状态行，
    看得出停在哪个等待点（nanosleep / IO / futex）。格式同 sample 那支：「== 进程 <号>（<名>，CPU <秒> 秒）」一段一个"""
    out = []
    for pid, (cpu, name) in sorted(t.items()):
        body = []
        for f in ('status', 'stack', 'wchan'):
            try:
                with open(f'/proc/{pid}/{f}') as h: v = h.read().strip()
            except OSError: continue
            if f == 'status': body += [ln for ln in v.splitlines() if ln.startswith('State:')]
            elif f == 'stack' and v: body.append(v); break
            elif f == 'wchan' and v not in ('', '0'): body.append(f'wchan: {v}')
        out.append(f'== 进程 {pid}（{name}，CPU {cpu:.1f} 秒）\n' + ('\n'.join(body) if body else '（没抓到：进程已退出或 /proc 读不到）') + '\n')
    try:
        with open(dest, 'w') as f: f.write('\n'.join(out))
        return dest
    except OSError: return None

def keep_dir():
    d = os.environ.get('S2A_NOSTALL_STACKS_DIR')
    if not d: return None
    try:
        os.makedirs(d, exist_ok=True)
        old = sorted((f for f in os.listdir(d) if f.startswith('nostall_stacks.') and f.endswith('.log')), key=lambda f: os.path.getmtime(os.path.join(d, f)))
        for f in old[:max(0, len(old) - 19)]: os.unlink(os.path.join(d, f))
    except OSError: return None
    return d
class Relay:
    """本命令自己的进度文件 → 调用方的进度文件：只抄整行（写到一半的行等下次），记最后一行与「有没有新行」。"""
    def __init__(self, own, up):
        self.own, self.up, self.off, self.last, self.grew = own, up, 0, None, False
    def pump(self):
        try:
            with open(self.own, 'rb') as f: f.seek(self.off); b = f.read()
        except OSError: return
        end = b.rfind(b'\n') + 1
        if not end: return
        chunk, self.off = b[:end], self.off + end
        self.last, self.grew = chunk.rstrip(b'\n').rsplit(b'\n', 1)[-1].decode('utf-8', 'replace'), True
        if self.up:
            try:
                with open(self.up, 'ab') as f: f.write(chunk)
            except OSError: pass
    def wait(self, p, poll):   # 同 p.wait(timeout=poll)，期间每 RELAY 秒转抄一次；进程退出时把剩下的抄完
        left = poll
        while True:
            step = min(RELAY, left)
            try: rc = p.wait(timeout=step)
            except subprocess.TimeoutExpired:
                self.pump(); left -= step
                if left <= 1e-9: raise
                continue
            self.pump(); return rc
    def pending(self):   # 最后一行的计数还没满（已完成 < 总数）：命令说过「后面还有」。计满之后的收尾（写产物、合并）多长没有协议可依，退回原口径
        f = (self.last or '').split('\t')
        try: return len(f) >= 4 and int(f[2]) < int(f[3])
        except ValueError: return False
    def where(self):   # 最后一行「时刻 阶段 已完成 总数」→「阶段 已完成/总数」
        f = (self.last or '').split('\t')
        return f'{f[1]} {f[2]}/{f[3]}' if len(f) >= 4 else (self.last or '?')

def main():
    a, watch = sys.argv[1:], []
    while len(a) >= 2 and a[0] == '--watch': watch.append(a[1]); a = a[2:]
    if len(a) < 3 or a[1] != '--': sys.exit('用法：nostall.py [--watch <目录或文件>]… <无进展秒> -- <命令…>')
    limit, cmd = float(a[0]), a[2:]
    poll = float(os.environ.get('S2A_NOSTALL_POLL', '30'))
    # 出包进度文件：调用方没设 S2A_PROGRESS 就自己建一份交给子进程并盯着（0400A3A01EE4C000：一台 Windows 出包机上由测试车道直接起出包、没设它，dsh_batch 编批库
    #   一小时一行进度都不写，被盯目录与日志也没动，正常在编被判挂死；玩家走作业层有它、不会这样）。放系统临时目录（不混进被盯的产物目录），退出时删掉
    up = os.environ.get('S2A_PROGRESS') or None   # 调用方的进度文件（没有就不转抄）
    own = os.path.join(tempfile.gettempdir(), f'nostall_progress.{os.getpid()}.tsv')
    if up and not os.environ.get('S2A_PROGRESS_WAIT'): os.environ['S2A_PROGRESS_WAIT'] = up + '.wait'   # 内存准入的排队行（tools/mem_admit.sh 写 <进度文件>.wait）留在调用方那份旁边，界面照常读到
    open(own, 'w').close(); os.environ['S2A_PROGRESS'] = own
    atexit.register(lambda: os.path.exists(own) and os.unlink(own))
    relay = Relay(own, up)
    watch.append(own)
    for fd in (1, 2):   # 标准输出 / 错误是日志文件就一并盯
        try:
            if stat.S_ISREG(os.fstat(fd).st_mode):
                if not WIN: watch.append(f'/dev/fd/{fd}')
                elif (path := win_fd_path(fd)): watch.append(path)   # Windows 没有 /dev/fd：按句柄取日志文件的真实路径（#680）
        except OSError: pass
    p = winproc().popen(cmd) if WIN else subprocess.Popen(cmd)
    def fwd(sig, _):
        for x in tree(p.pid):
            try: os.kill(x, sig)
            except ProcessLookupError: pass
            except OSError:   # Windows：进程已退出时 os.kill 报 WinError 87 等，不是 ProcessLookupError
                if not WIN: raise
    signal.signal(signal.SIGTERM, fwd); signal.signal(signal.SIGINT, fwd)
    last_cpu, last_fp, last_io, since = -1.0, footprint(watch), {}, time.time()
    since_out = since
    early_due, early_n = True, 0   # 先抓栈：本段停顿还没抓过 / 已抓份数
    since_prog = since
    while True:
        try: rc = relay.wait(p, poll); return rc if rc >= 0 else 128 - rc
        except subprocess.TimeoutExpired: pass
        if relay.grew: since_prog, relay.grew = time.time(), False
        t = tree(p.pid); c = sum(v[0] for v in t.values()); fp = footprint(watch)
        comp = sorted({v[1] for v in t.values() if COMPILER.match(v[1])})
        io = diskio(t)   # 按进程比（进程退出不让合计倒退）；新出现的进程和 0 比
        out = fp != last_fp
        moved = out or c > last_cpu or comp or any(v > last_io.get(x, 0) for x, v in io.items())
        last_cpu, last_fp, last_io = max(c, last_cpu), fp, io
        now = time.time()
        if out: since_out = now
        if moved: since = now
        if out: early_due = True
        elif early_due and early_n < EARLY_MAX and now - since_out >= limit and now - since < limit and not (relay.pending() and now - since_prog >= limit):   # 进度判卡死那一刻直接停（停前照样抓栈），不先打黄
            # 先抓栈不停（12-16 D-N2YW：Mac 出包收尾一小时没产出，看门狗 3600 秒才停；玩家中途取消 / 退出时走不到停树那一步，一份栈都没有，定不了因）：
            #   产出连续 <无进展秒>（出包链 600 = 10 分钟）没前进就先抓一次各进程调用栈，进程照跑；产出再前进算新一段，下一段停顿再抓，一次运行至多 EARLY_MAX 份。
            #   文件名 nostall_stacks.<号>.slow<n>.log 同停树那份的样式：出库失败 / 取消收尾（direct_lib keep_failed_logs）照样挪进 .failed/、诊断包收
            early_due, early_n = False, early_n + 1
            d = next((w for w in watch if os.path.isdir(w)), None) or keep_dir()
            got = d and stacks(t, os.path.join(d, f'nostall_stacks.{p.pid}.slow{early_n}.log'))
            print(f'【黄】无进展看门狗：{" ".join(cmd)[:160]} 产出 {now - since_out:.0f} 秒没前进（进程在忙，先不停）：'
                  + (f'已抓各进程调用栈 {got}' if got else '调用栈没抓成（没有可写的被盯目录或平台不支持）'), file=sys.stderr, flush=True)
            continue
        if relay.pending() and now - since_prog >= limit:
            print(f'【红】无进展看门狗：{" ".join(cmd)[:160]} 出包进度 {now - since_prog:.0f} 秒没前进（上限 {limit:.0f} 秒），停在「{relay.where()}」；'
                  f'进程还在忙（CPU {c:.1f} 秒、编译子进程 {", ".join(comp) or "无"}）不算进展，判卡死、停掉', file=sys.stderr, flush=True)
        elif now - since >= limit:
            print(f'【红】无进展看门狗：{" ".join(cmd)[:160]} {limit:.0f} 秒没有任何进展——进程树 CPU 时间没涨（停在 {c:.1f} 秒）、磁盘读写字节没涨、'
                  f'被盯的输出 / 日志没有新写入（{len(watch)} 处）、树里没有编译子进程，判挂死、停掉', file=sys.stderr, flush=True)
        elif now - since_out >= limit * OUT_X:
            print(f'【红】无进展看门狗：{" ".join(cmd)[:160]} {limit * OUT_X:.0f} 秒产出没有前进——被盯的输出 / 日志 / 出包进度（{len(watch)} 处）一次新写入都没有，'
                  f'进程却还在忙（CPU {c:.1f} 秒、编译子进程 {", ".join(comp) or "无"}），判卡死、停掉', file=sys.stderr, flush=True)
        else: continue
        # 没有被盯目录（门禁步级 tools/gate.sh 只盯日志文件）就写进 S2A_NOSTALL_STACKS_DIR（12-15：原先没目录就不抓，步级挂死连栈都没有）；该目录只留最近 20 份
        d = next((w for w in watch if os.path.isdir(w)), None) or keep_dir()
        print('  停的时候还在的进程：' + '、'.join(f'{n or "?"}（{x}，CPU {s:.1f} 秒）' for x, (s, n) in sorted(t.items())), file=sys.stderr, flush=True)   # Windows 没有调用栈可抓，至少知道卡在哪个工具
        got = d and stacks(t, os.path.join(d, f'nostall_stacks.{p.pid}.log'))
        if got: print(f'  停之前各进程的调用栈（{len(t)} 个进程）：{got}', file=sys.stderr, flush=True)
        fwd(signal.SIGTERM, None)
        try: p.wait(timeout=10)
        except subprocess.TimeoutExpired: fwd(getattr(signal, 'SIGKILL', signal.SIGTERM), None); p.wait()   # Windows 的 os.kill 本就是 TerminateProcess
        return 124

if __name__ == '__main__': sys.exit(main())
