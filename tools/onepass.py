# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""大文件只从盘上读一遍：按块找出有哪些标记、记下要逐个读的标记的全部位置，之后按位置读，不再对整份映射扫第二遍。
直连库抽取（translator/shader_split.py）与 S2Arm 抽取（graphics/tools/shbake/nxsh_extract.py）共用这一份；各自只给自己的标记表。

#3323 鸿蒙 Pura X：一款 13.6 GB 单文件 CPK 出包卡在第 3 步。两路抽取都对整份映射扫了不止一遍（「有没有标记」七八遍、找 BNSH / 控制段 / 机器码头
又各一遍），扫过的文件页全算进本进程常驻且不放，手机内存装不下整份、换页换出又读回；MateBook 32 GB 上两路的工作进程各涨到 13 GB 常驻。
按块 read 进一块缓冲区扫、扫完即丢：本进程常驻只有一块，与文件大小无关（madvise DONTNEED 在 macOS / iOS 上对文件映射不降常驻，实测，所以不经映射）。
"""
import mmap
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); from progress import Ticker   # the pack progress protocol (tools/progress.py)
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'graphics', 'nvn', 'tools')); import romfs_list

CHUNK = 64 << 20   # 一块的大小：块内各标记逐个 find 时页已在内存，整份文件只从盘上读一遍


def one_pass(d, needles, where=(), stage='直连库·大文件扫描'):
    """大文件里有哪些标记：按 CHUNK 分块、整份只读一遍（块与块重叠最长标记长 - 1，跨块边界的标记照样认得），返回在的那些。
    map_big 出来的映射带 source（文件, 起点）：按块 read 进一块缓冲区扫、扫完即丢；不带 source 的在映射上按块找。
    扫的时候按 MB 报进度（阶段 stage，S2A_PROGRESS 由父进程环境传进工作进程）：长文件不再整段没有进度。
    where 里的标记同一遍记下全部命中位置（升序、不重叠，同 re.finditer）→ 返回 (在的标记, {标记: [位置…]})；给了 where 就读到底、不提前停"""
    n, over = len(d), max(len(x) for x in tuple(needles) + tuple(where)) - 1
    left, found = list(needles), set()
    pos = {x: [] for x in where}; nxt = {x: 0 for x in where}   # nxt：下一处命中最早从哪起（不重叠）
    tk = Ticker(stage, max(1, n >> 20)) if n > CHUNK else None
    src = getattr(d, 'source', None)   # map_big 记下的（文件, 起点）：按块 read 进一块缓冲区扫，不经映射
    f = open(src[0], 'rb') if src else None
    buf = None
    try:
        for s in range(0, n, CHUNK):
            e = min(n, s + CHUNK + over)
            if f:
                f.seek(src[1] + s); buf = f.read(e - s)
                find = lambda x, i: buf.find(x, i)
            else: find = lambda x, i: (lambda r: r - s if r >= 0 else -1)(d.find(x, s + i, e))   # 不带源文件的映射：在映射上按块找（块内相对位置）
            hit = [x for x in left if find(x, 0) >= 0]
            for x in where:   # 起点落在本块 [s, s + CHUNK) 的才记，重叠段归后一块；跳过与上一处重叠的（同 re.finditer）
                i = find(x, max(0, nxt[x] - s))
                while 0 <= i < CHUNK:
                    pos[x].append(s + i); nxt[x] = s + i + len(x); i = find(x, i + len(x))
            buf = None
            for x in hit: found.add(x); left.remove(x)
            if tk: tk.update(min(n, s + CHUNK) >> 20)
            if not left and not where: break
    finally:
        if f: f.close()
    if tk: tk.update(tk.total)
    return (found, pos) if where else found


class OnePass:
    """大文件映射的「多字节包含」与命中位置（Mapped / MappedSpan 混入；NEEDLES / WHERE / STAGE 由 classes() 按调用方的标记表给）：
    问的是 NEEDLES 里的标记、或要 WHERE 里标记的位置时，第一次问就 one_pass 一遍全记下，之后直接查；别的内容照旧 find / finditer"""
    STAGE = '直连库·大文件扫描'
    @staticmethod
    def NEEDLES(): return ()
    @staticmethod
    def WHERE(): return ()
    def __contains__(self, x):
        if not isinstance(x, (bytes, bytearray)): x = bytes([x])
        x = bytes(x)
        if x in self.NEEDLES(): return x in self._scan()[0]
        return self.find(x) >= 0
    def _scan(self):
        if getattr(self, '_present', None) is None:
            if self.WHERE(): self._present, self._where = one_pass(self, self.NEEDLES(), self.WHERE(), self.STAGE)
            else: self._present, self._where = one_pass(self, self.NEEDLES(), (), self.STAGE), {}
        return self._present, self._where
    def offsets(self, x):
        """x 的全部命中位置（at() 用）：WHERE 里的标记取 one_pass 记下的；别的标记照旧 re.finditer（经映射，调用方自己担读整份的代价）"""
        x = bytes(x)
        if x in self.WHERE(): return self._scan()[1][x]
        return [m.start() for m in re.finditer(re.escape(x), self)]


def at(d, x):
    """d 里 x 的全部命中位置（升序、不重叠，同 re.finditer）：大文件映射（OnePass）取 one_pass 那一遍记下的，不再对整份映射扫第二遍；bytes 照旧 finditer"""
    return d.offsets(x) if isinstance(d, OnePass) else [m.start() for m in re.finditer(re.escape(x), d)]


def classes(needles, where, stage):
    """needles / where：调用方给标记表的函数（第一次用时才取，标记常量可以定义在调用方模块后面）。按它们造一对大文件映射类：Mapped（整份文件 / 镜像里对齐的一段，mmap 子类）、MappedSpan（镜像里不对齐的一段，romfs_list._ImageSpan 子类）。
    裸 mmap 与 bytes 有两处悄悄不同：`b'BNSH' in m` 只按单字节比、永远 False，遍历给 1 字节 bytes 而不是整数；这两处在这里补齐。
    切片、len、下标、find、re、struct 本来就一致；别的 bytes 方法没有，会直接报错"""
    attrs = {'NEEDLES': staticmethod(lambda: tuple(needles())), 'WHERE': staticmethod(lambda: tuple(where())), 'STAGE': stage,
             '__iter__': lambda self: iter(memoryview(self))}
    return type('Mapped', (OnePass, mmap.mmap), dict(attrs)), type('MappedSpan', (OnePass, romfs_list._ImageSpan), dict(attrs))


def map_big(path, Mapped, MappedSpan):
    """大文件按 Mapped 映射（同 Mapped(open(path).fileno(), 0, ACCESS_READ)）。RomFS 只有镜像 romfs.std（不落散文件，Windows 单一 IMG 出包正是这样）时
    映射镜像里那一段：起点按映射粒度对齐就是镜像上的 Mapped，不对齐就是 MappedSpan（同 romfs_list.map_file，#1439）；都是文件映射、零拷贝，页走系统文件缓存。
    原先拷进同长的匿名映射：大乱斗特别版 RomFS 那个约 16 GB 的单文件一拷就是 16 GB，15 GB 内存的 Windows 机在「直连抽取 0/114」卡死、整机换页（#1560）。
    Python 3.12 以下没有 __buffer__（PEP 688），不对齐时正则 / struct 拿不到平移后的内容，才退回拷贝"""
    try:
        with open(path, 'rb') as f: m = Mapped(f.fileno(), 0, access=mmap.ACCESS_READ)
        m.source = (path, 0); return m
    except FileNotFoundError:
        pass
    hit = romfs_list._in_image(path)
    if hit is not None and hit[1] in hit[0]:
        im, rel = hit; start, size = im.span(rel); delta = start % mmap.ALLOCATIONGRANULARITY
        if size and (delta == 0 or sys.version_info >= (3, 12)):
            with open(im.path, 'rb') as g:
                m = Mapped(g.fileno(), size, offset=start, access=mmap.ACCESS_READ) if delta == 0 else \
                    MappedSpan(mmap.mmap(g.fileno(), size + delta, offset=start - delta, access=mmap.ACCESS_READ), delta, size)
                m.source = (im.path, start); return m
    n = romfs_list.file_size(path); m = Mapped(-1, n)
    with romfs_list.open_file(path) as f:
        view, got_at = memoryview(m), 0
        try:
            while got_at < n:
                got = f.readinto(view[got_at:got_at + (8 << 20)])
                if not got: raise OSError(f'{path}：从 RomFS 镜像读短了（{got_at} / {n} 字节）')
                got_at += got
        finally:
            view.release()
    return m
