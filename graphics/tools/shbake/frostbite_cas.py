# Frostbite 引擎的数据卷 *.cas（同目录树里配 .toc 索引，文件头 00 D1 CE 0x）：nxsh_extract.work 认出后按块解开、分窗交给 visit。
#   12-21 #3315：一款大型体育游戏 Switch 版 RomFS 52 份 cas 共 32.8 GB，着色器在其中几份里按块 Oodle 压缩，直连抽取原先扫到的全是压缩字节、0 支。
# 布局（真包量过）：卷里是首尾相接的块，每块 8 字节块头 {原长 u32 大端, 压缩码 u8, 标志 u8（高 4 位 0x7、低 4 位 = 压缩长的高 4 位）, 压缩长低 16 位 u16 大端}，
#   紧跟压缩长字节；一份资源 = 连着的若干块（原长多为 0x40000）。块链之间夹着不带块头的裸数据（未压缩存放的资源）与对齐用的零。
#   不读 .toc：资源边界不靠索引，按文件顺序解开、首尾相接后交给现有扫描（控制段 + 机器码相邻配对），资源跨块照样连得上。
# 认块不看压缩码的取值（各版本 Frostbite 不同）：不压缩（压缩长 = 原长）或载荷开头是 Oodle 块头 / zstd 帧头 / zlib 头才算块；
#   块头对不上的地方当裸数据，往后找「本块与下一块都像块头」的位置续走。
import os, re, zlib
from unreal_pak import OODLE_HEADS   # Oodle 块头（Kraken / Mermaid / Selkie / Leviathan），全仓一处

EXT = '.cas'
MAXRAW = 1 << 24                     # 一块原长上限（真包 0x40000；留余量）
ZSTD = b'\x28\xb5\x2f\xfd'
_HDR = re.compile(rb'(?s)[\x00\x01]...[\x00-\xff][\x70-\x7f]')   # 原长 ≤ 1 << 24 → 首字节 0 / 1；标志高 4 位 0x7
WIN, OVL = 128 << 20, 16 << 20       # 分窗交给 visit：每窗约 WIN 字节，与上一窗重叠 OVL（跨窗的着色器在后一窗完整出现；单支远小于 16 MB）
PROBE, PROBE_RUN = 4 << 20, 4        # 认卷：开头 PROBE 字节里要有一处起连着 PROBE_RUN 块都对得上


def _zlib_head(b):
    return len(b) >= 2 and b[0] & 0x0F == 8 and (b[0] << 8 | b[1]) % 31 == 0


def kind(m, o, n):
    """o 处的块 → ('raw' | 'oodle' | 'zstd' | 'zlib', 原长, 压缩长)；不像块头 → None。m 可切片（bytes / mmap），n = 卷长"""
    if o + 8 > n: return None
    h = m[o:o + 8]
    raw = int.from_bytes(h[:4], 'big'); fl = h[5]; cl = (fl & 0x0F) << 16 | int.from_bytes(h[6:8], 'big')
    if fl & 0xF0 != 0x70 or not 0 < raw <= MAXRAW or not cl or o + 8 + cl > n: return None
    if cl == raw: return 'raw', raw, cl
    p = m[o + 8:o + 12]
    if p[:2] in OODLE_HEADS: return 'oodle', raw, cl
    if p[:4] == ZSTD: return 'zstd', raw, cl
    if _zlib_head(p): return 'zlib', raw, cl
    return None


def _pair(m, o, n):   # 本块像、且下一块也像（或本块正好到卷尾）：续走的起点要两块连上，防裸数据里碰巧像块头的 8 字节
    k = kind(m, o, n)
    if not k: return False
    q = o + 8 + k[2]
    return q == n or kind(m, q, n) is not None


def walk(m, n):
    """按文件顺序 → ('blk', 偏移, 种类, 原长, 压缩长) / ('gap', 偏移, 长)：块链走不下去的地方是一段裸数据，到下一处两块连得上的块头为止。
    块链上（卷开头、上一块之后、裸数据之后已核过两块连得上的续走处）块头像就认：资源的末块后面紧跟裸数据，不能要求它的下一块也像
    （12-21 首版要求了，每份资源的末块被当裸数据、压缩字节原样进扫描）"""
    o = 0
    while o < n:
        k = kind(m, o, n)
        if k:
            yield ('blk', o) + k; o += 8 + k[2]; continue
        s = o; r = _HDR.search(m, o + 1)
        while r and not _pair(m, r.start(), n): r = _HDR.search(m, r.start() + 1)
        o = r.start() if r else n
        yield 'gap', s, o - s


def recognize(name, m, n):
    """文件名 *.cas，且开头 PROBE 字节里有一处起连着 PROBE_RUN 块都对得上（卷开头可能先是一段裸数据）"""
    if not os.fspath(name).lower().endswith(EXT): return False
    end = min(n, PROBE); r = _HDR.search(m, 0, end)
    while r:
        o, run = r.start(), 0
        while run < PROBE_RUN and o < n:
            k = kind(m, o, n)
            if not k: break
            run += 1; o += 8 + k[2]
        if run == PROBE_RUN or (run and o == n): return True
        r = _HDR.search(m, r.start() + 1, end)
    return False


def decode(m, blk, oodle):
    """一块 → 原文字节；解出长度不符抛 ValueError（oodle(压缩字节, 原长) = 游戏自带解码器）"""
    _, o, k, raw, cl = blk
    p = bytes(m[o + 8:o + 8 + cl])
    if k == 'raw': return p
    if k == 'oodle':
        if oodle is None: raise RuntimeError('Frostbite cas 的块要 Oodle 解码器')
        b = oodle(p, raw)
    elif k == 'zstd':
        import zstd_lib
        b = zstd_lib.decompress(p, max_length=raw)
    else: b = zlib.decompress(p)
    if b is None or len(b) != raw: raise ValueError(f'Frostbite cas：{o:#x} 处的块解出 {len(b) if b else 0} 字节，要 {raw}')
    return b


def windows(m, n, oodle, stat, win=None, ovl=None):
    """按文件顺序解开（块解压、裸数据原样）首尾相接，每攒够 win 字节交出一窗（与上一窗重叠 ovl 字节）；stat 记块数 / 各种类 / 裸数据字节。
    链尾块（_pair 判否）解不开按裸数据收；两块连得上的块解不开抛 ValueError（RuntimeError = 没有 Oodle 解码器，照旧抛）。
    win / ovl 缺省取调用时的模块值 WIN / OVL（不在定义时绑死：单测改模块值要生效）"""
    win = WIN if win is None else win; ovl = OVL if ovl is None else ovl
    buf, size, tail = [], 0, b''
    for it in walk(m, n):
        if it[0] == 'blk':
            try: b = decode(m, it, oodle); stat[f'Frostbite cas 块（{it[2]}）'] += 1
            except (ValueError, zlib.error):
                # 链尾块（下一块不像块头，_pair 判否）解不开：卷里留着的旧数据恰好带一个像样的块头（12-21 真卷 installpackage_03/cas_02 @0x2f5659fe：
                #   原长 0x40000、载荷 8C 0C、其后是乱字节，游戏解码器判损坏），按裸数据收；两块连得上的块解不开照旧报错（不悄悄吞掉真块）
                if _pair(m, it[1], n): raise
                b = bytes(m[it[1]:it[1] + 8 + it[4]]); stat['Frostbite cas 链尾块解不开（按裸数据）'] += 1
        else: b = bytes(m[it[1]:it[1] + it[2]]); stat['Frostbite cas 裸数据（字节）'] += len(b)
        buf.append(b); size += len(b)
        if size >= win:
            d = tail + b''.join(buf); yield d
            tail = d[-ovl:] if ovl else b''; buf, size = [], 0
    if buf: yield tail + b''.join(buf)


def needs_decoder(m, n):
    """卷里有 Oodle 块（要游戏自带解码器）→ True；遇到第一块就停"""
    return any(it[0] == 'blk' and it[2] == 'oodle' for it in walk(m, n))


def need(dirs):
    """RomFS / 追加内容目录里第一份认得出、且有 Oodle 块的 Frostbite cas → 相对路径；没有 → None"""
    import os, sys
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'nvn', 'tools')); import romfs_list
    for d in dirs:
        if not romfs_list.is_dir(d): continue
        for e in romfs_list.heads(d).files():
            if e.error is not None or not e.name.lower().endswith(EXT) or not e.size: continue
            with romfs_list.map_file(e.path) as m:
                if recognize(e.name, m, e.size) and needs_decoder(m, e.size): return e.rel
    return None


if __name__ == '__main__':   # frostbite_cas.py need <目录>…：有要游戏 Oodle 解码器的 Frostbite cas → 打印第一个、退 0；没有退 1；判不了退 2（pack/decoder_need.sh、pack/stage_extract.sh）
    import sys
    if len(sys.argv) < 3 or sys.argv[1] != 'need': print('用法：frostbite_cas.py need <目录>…', file=sys.stderr); sys.exit(2)
    try: r = need(sys.argv[2:])
    except Exception as e: print(f'frostbite_cas need 失败：{type(e).__name__}: {e}', file=sys.stderr); sys.exit(2)
    if r: print(f'{r}：Frostbite cas 按块压缩（Oodle，要游戏自带解码器）')
    sys.exit(0 if r else 1)
