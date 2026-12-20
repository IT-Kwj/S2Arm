#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 大文件按块读一遍、各扫描按记下的位置读的单测（graphics/tools/shbake/nxsh_extract.py 的大文件路 + tools/onepass.py）：约 5 秒，退出 0 = 全过。
# 背景（#3323 鸿蒙 Pura X）：13.6 GB 单文件 CPK 在 work 的大文件路上，_scan_blob / scan_adj / scan_spch 各自对整份映射 re.finditer（控制段魔数两遍、
#   机器码头、BNSH、HCPS），扫过的文件页全算进工作进程常驻；手机内存装不下整份时换页换出又读回，第 3 步「抽取·S2Arm 147/147」之后没有输出。
# 构造（期望按格式手算：键 = sha256(控制段 ‖ 机器码) 前 16 位，同 t_mmap_contains.py）：
#   ① 一块 1 MB（onepass.CHUNK 调小）、约 3.5 MB 的文件里放 4 对「控制段后紧跟带头机器码」（第 2 对跨第一、二块边界，第 4 对贴文件尾）
#      + 1 个 SPCH（跨第二、三块边界）：bytes 直接扫 → 4 条 @adj + 2 条 #spch，键 = 手算；
#   ② 同一份写成文件按 onepass.map_big（BigMapped）映射再扫：记录、统计与 ① 逐条相同；BigMapped 上各标记的位置与 bytes 的 re.finditer 相同；
#   ③ 256 MB 文件（块 8 MB）只有开头一对：映射着跑 _scan_blob 后本进程常驻涨幅 < 4 块（32 MB）；
#      负对照：同一份文件按改前的裸映射（romfs_list.map_file）跑 _scan_blob，常驻涨幅 ≥ 128 MB（经映射扫的页全算进常驻；判据能分出两种读法）。
#   ④ 进度（work，3 个文件：两个小文件 + ① 那份大文件，BIG 调到 1 MB）：扫大文件时共享计数 = 2（前两个扫完；按「开始扫」计会是 3 = 满格），
#      work 返回后 = 3；进度文件里「抽取·S2Arm·大文件扫描」一项总数 = 大文件 MB 数 3（3.5 MB 取整），末行做到 3。
import collections, hashlib, os, re, struct, sys, tempfile
D = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, os.path.abspath(D)); import nxsh_extract as X
import onepass, romfs_list   # nxsh_extract 已把 tools/ 与 graphics/nvn/tools 放进 sys.path
CM, MG, CN = X.CTL_MAGIC, X.CODE_HDR, 0x880
fail = 0
def check(ok, what):
    global fail
    print(('✓ ' if ok else '✗ ') + what)
    if not ok: fail += 1
def shader(ty, seed, n):   # ty：1 vs / 5 ps；控制段 +0x20 自身长、+0x704 机器码长
    code = bytearray(n); code[:16] = MG; struct.pack_into('<I', code, 0x30, ty << 10); code[0x40:0x48] = struct.pack('<Q', seed)
    for i in range(0x48, n, 8): struct.pack_into('<Q', code, i, (seed * 0x9e3779b97f4a7c15 + i) & 0xffffffffffffffff)   # 像指令的非零字节
    ctl = bytearray(CN); ctl[:8] = CM; struct.pack_into('<I', ctl, 0x20, CN); struct.pack_into('<I', ctl, 0x704, n); ctl[0x100] = seed & 0xff
    return bytes(ctl), bytes(code)
def key(ctl, code): return hashlib.sha256(ctl + code).hexdigest()[:16]
def spch(prog):   # 一个 SLCT、一个程序（同 t_mmap_contains.py）
    ctl_area = b''.join(c for c, _ in prog); code_area = b''.join(d for _, d in prog)
    s = bytearray(0x48); s[:4] = b'SLCT'; struct.pack_into('<I', s, 4, 0x1003); struct.pack_into('<I', s, 0x10, 1); struct.pack_into('<I', s, 0x1c, 0x40)
    struct.pack_into('<4I', s, 0x28, 0, len(ctl_area), 0, len(code_area)); struct.pack_into('<II', s, 0x40, 0, 0); s += bytes((-len(s)) % 16)
    to = 0x30; sb = 0x40; co = sb + len(s); co += (-co) % 0x100; xo = co + len(ctl_area); xo += (-xo) % 0x100
    out = bytearray(xo + len(code_area))
    struct.pack_into('<12I', out, 0, 0x53504348, 0x3f2, to, 1, 0, 0, sb, len(s), xo, len(code_area), co, len(ctl_area))
    struct.pack_into('<II', out, to, 0, 0); out[sb:sb + len(s)] = s; out[co:co + len(ctl_area)] = ctl_area; out[xo:] = code_area
    return bytes(out)
def scan(data):
    rows, blobs, stat = [], {}, collections.Counter()
    X._scan_blob('big.bin', data, rows, blobs, stat); return rows, stat
def rss():
    if sys.platform == 'darwin':
        import ctypes, ctypes.util
        class Info(ctypes.Structure): _fields_ = [('virtual_size', ctypes.c_uint64), ('resident_size', ctypes.c_uint64), ('resident_size_max', ctypes.c_uint64),
                                                  ('user_time', ctypes.c_uint64 * 2), ('system_time', ctypes.c_uint64 * 2), ('policy', ctypes.c_int), ('suspend_count', ctypes.c_int)]
        lib = ctypes.CDLL(ctypes.util.find_library('System')); i = Info(); n = ctypes.c_uint32(ctypes.sizeof(Info) // 4)
        lib.task_info(lib.mach_task_self(), 20, ctypes.byref(i), ctypes.byref(n)); return i.resident_size   # 20 = MACH_TASK_BASIC_INFO
    with open('/proc/self/statm') as f: return int(f.read().split()[1]) * os.sysconf('SC_PAGE_SIZE')

tmp = tempfile.mkdtemp()
try:
    onepass.CHUNK = 1 << 20; C = onepass.CHUNK
    pairs = [shader(1 + 4 * (i % 2), 0x1000 + i, 0x400 + 0x80 * i) for i in range(4)]
    prog = [shader(1, 0x2001, 0x300), shader(5, 0x2002, 0x340)]
    N = 3 * C + C // 2; buf = bytearray(N)
    def put(at, b): buf[at:at + len(b)] = b
    put(0x1000, pairs[0][0] + pairs[0][1])
    put(C - 0x300, pairs[1][0] + pairs[1][1])        # 跨第一、二块边界（控制段在第一块尾，机器码在第二块）
    put(2 * C - 0x40, spch(prog))                     # SPCH 跨第二、三块边界
    put(2 * C + 0x8000, pairs[2][0] + pairs[2][1])
    t = pairs[3][0] + pairs[3][1]; put(N - len(t), t)  # 贴文件尾
    want = sorted([key(c, d) for c, d in pairs] + [key(c, d) for c, d in prog])
    rb, sb = scan(bytes(buf))
    check(sorted(k for k, *_ in rb) == want, f'① bytes 直接扫：{len(rb)} 条，键 = 手算 {len(want)} 条（4 对相邻 + SPCH 2 支）')
    p = os.path.join(tmp, 'big.bin')
    with open(p, 'wb') as f: f.write(buf)
    m = onepass.map_big(p, X.BigMapped, X.BigSpan)
    check(isinstance(m, onepass.OnePass) and getattr(m, 'source', None) == (p, 0), '② map_big 给的是带源文件的 BigMapped（按块 read，不经映射）')
    rm, sm = scan(m)
    check(rm == rb and sm == sb, f'② 映射着扫：记录 {len(rm)} 条、统计与 ① 逐条相同')
    got = {x: onepass.at(m, x) for x in X._big_where()}; want_pos = {x: [h.start() for h in re.finditer(re.escape(x), bytes(buf))] for x in X._big_where()}
    check(got == want_pos, '② 各标记位置同 bytes 的 re.finditer（' + '、'.join(f'{len(v)}' for v in want_pos.values()) + ' 处）')
    del m

    import multiprocessing as mp
    d4 = os.path.join(tmp, 'w4'); os.makedirs(d4); fs = []
    for nm, b in (('a.bin', b'\0' * 4096), ('b.bin', b'\1' * 4096), ('c.bin', bytes(buf))):
        fs.append(os.path.join(d4, nm)); open(fs[-1], 'wb').write(b)
    cnt = mp.Value('i', 0); X._pool_init(cnt); seen = []; orig = X.scan_blob; big0 = X.BIG
    def spy(path, data, *a, **k):   # 只记大文件那一次（小文件经 visit 也进 scan_blob，给的是 bytes）
        if isinstance(data, onepass.OnePass): seen.append(cnt.value)
        return orig(path, data, *a, **k)
    prog = os.path.join(tmp, 'progress.tsv'); os.environ['S2A_PROGRESS'] = prog
    X.scan_blob, X.BIG = spy, 1 << 20
    try: X.work((d4, fs, os.path.join(tmp, 'out4')))
    finally: X.scan_blob, X.BIG = orig, big0; X._pool_init(None); del os.environ['S2A_PROGRESS']
    check(seen == [2], f'④ 扫大文件时共享计数 = 2（前两个扫完才计；按开始扫计 = 3 满格）：真结果 {seen}')
    check(cnt.value == 3, f'④ work 返回后共享计数 = 3：真结果 {cnt.value}')
    rows4 = [l.split('\t') for l in open(prog, encoding='utf-8').read().splitlines()] if os.path.exists(prog) else []
    sub = [(int(r[2]), int(r[3])) for r in rows4 if len(r) == 4 and r[1] == '抽取·S2Arm·大文件扫描']
    check(bool(sub) and sub[-1] == (N >> 20, N >> 20) and all(t == N >> 20 for _, t in sub),
          f'④ 大文件按 MB 报子进度：「抽取·S2Arm·大文件扫描」总数 {N >> 20}、末行做满：真结果 {sub}')

    onepass.CHUNK = 8 << 20; C = onepass.CHUNK
    big = os.path.join(tmp, 'huge.bin'); blk = bytes([0x5a]) * (1 << 20)
    with open(big, 'wb') as f:
        f.write(pairs[0][0] + pairs[0][1])
        for _ in range(256): f.write(blk)
    m = onepass.map_big(big, X.BigMapped, X.BigSpan); r0 = rss(); r, _ = scan(m); grow = rss() - r0
    print(f'   常驻涨幅 {grow >> 20} MB（256 MB 文件、块 {C >> 20} MB）')
    check(grow < 4 * C and [k for k, *_ in r] == [key(*pairs[0])], '③ 映射着扫 256 MB 文件：常驻涨幅 < 4 块（32 MB），认出开头那一对')
    del m
    print('【负对照开始】改前的裸映射扫同一份 256 MB 文件，常驻必涨（判据分得出两种读法）')
    raw = romfs_list.map_file(big); r0 = rss(); scan(raw); grow_raw = rss() - r0; raw.close()
    print(f'   负对照（改前的裸映射）常驻涨幅 {grow_raw >> 20} MB')
    check(grow_raw >= 128 << 20, '③ 负对照：裸映射（改前读法）扫完常驻涨幅 ≥ 128 MB（判据分得出两种读法）')
    print('【负对照结束】')
finally:
    import shutil; shutil.rmtree(tmp, ignore_errors=True)
print(f'期望 大文件按块读一遍 全过 → 真结果 {"全过" if not fail else f"失败 {fail} 项"}')
sys.exit(1 if fail else 0)
