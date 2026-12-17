# UE3 式资源包（包标签 9E2A83C1，0100F2200C984000 的 *.xxx，着色器在 *_shaders.xxx 里）：nxsh_extract.visit 认出后把包内容解压成一份再走 visit。
#   12-17 #3288 / D-CQQF：这款 712 个 *_shaders.xxx 按块 Oodle Kraken 压缩（块头 8C 06，熵 7.99），抽取原先扫到的全是压缩字节、直连抽取 0 支。
# 布局：文件开头是不压缩的包头（首 4 字节即包标签），其后是首尾相接的压缩段，一直到文件尾（也有整文件就是压缩段、没有包头的）。每段：
#   段头 {标签, 块长, 压缩总长, 原文总长}，紧跟每块一对 {压缩长, 原长}，再紧跟各块压缩字节；字段宽 u32（经典 UE3）或 u64（这款，标签高 32 位为 0）。
#   各段原文按顺序首尾相接 = 包头之后的包内容（段原文长 ≤ 块长 × 块数、块原长之和 = 段原文总长）。
# 只有从某个标签起能一段接一段恰好走到文件尾、且首块是 Oodle 块头，才认作压缩包；不压缩的 UE3 包、别的压缩（同布局的纹理缓存 *.tfc）认不出，照旧走盲扫（原先能抽到的不变）。
# 块用游戏自带的 Oodle 解码器解（nxsh_extract.pkz_oodle，宿主工具模式，同 PKZ / UE pak）；解出长度不符或越界抛 ValueError。
import struct
from unreal_pak import OODLE_HEADS   # Oodle 块头（Kraken / Mermaid / Selkie / Leviathan），全仓一处

TAG = b'\xc1\x83\x2a\x9e'
_W = ((4, '<I'), (8, '<Q'))   # 字段宽：u32 / u64


def _seg(get, n, p, w):
    """p 处一段 → (块列表 [(压缩长, 原长)], 块数据起点, 段尾偏移)；不像一段返回 None。get(偏移, 长) 取字节（整读的包或按需读盘）、n = 文件长"""
    f = '<I' if w == 4 else '<Q'
    if p + 4 * w > n: return None
    tag, bs, cs, us = struct.unpack('<' + f[1] * 4, get(p, 4 * w))
    if tag != 0x9E2A83C1 or not (0x1000 <= bs <= 1 << 24) or not (0 < cs <= n) or not (0 < us <= 1 << 31): return None
    nb = -(-us // bs); q = p + 4 * w
    if q + 2 * w * nb > n: return None
    v = struct.unpack('<' + f[1] * 2 * nb, get(q, 2 * w * nb)); bl = list(zip(v[0::2], v[1::2]))
    if sum(c for c, _ in bl) != cs or sum(u for _, u in bl) != us or any(not (0 < u <= bs) or c <= 0 for c, u in bl): return None
    e = q + 2 * w * nb + cs
    return (bl, q + 2 * w * nb, e) if e <= n else None


def _chain(get, n, starts):
    for s in starts:
        for w, _ in _W:
            p, segs = s, []
            while p < n:
                r = _seg(get, n, p, w)
                if not r: break
                segs.append((r[1], r[0])); p = r[2]
            if segs and p == n:   # 首块是 Oodle 块头才算：同布局的纹理缓存 *.tfc 走别的压缩（0100D560102C8000 / 0100DE70085E8000 真包量过），不认、照旧盲扫
                return (s, w, segs) if get(segs[0][0], 2) in OODLE_HEADS else None
    return None


def _starts(head):   # 段链可能的起点：0（整文件就是压缩段、没有包头，同款 *.psf / *.tfc，真包量过），再按顺序是包头之后各处标签
    yield 0
    s = head.find(TAG, 1)
    while s >= 0: yield s; s = head.find(TAG, s + 1)


def chain(d):
    """→ (包头长, 字段宽, [(段数据起点, 块列表)])：从某个标签起（含 0：没有包头）一段接一段恰好走到文件尾；没有 → None"""
    if bytes(d[:4]) != TAG: return None
    return _chain(lambda o, k: bytes(d[o:o + k]), len(d), _starts(d))


SCAN = 1 << 18   # 按需读盘判时只在开头这么多字节里找段链起点（真包的包头 0x7e9 字节）


def chain_file(f, n):
    """同 chain，但只读段头与块表、跳过块数据（出包前判要不要游戏解码器用，不整读文件）；f = 可 seek 的文件、n = 文件长"""
    def get(o, k): f.seek(o); return f.read(k)
    head = get(0, min(n, SCAN))
    return _chain(get, n, _starts(head)) if head[:4] == TAG else None


def recognize(data):
    """包头探测（big_split 只给开头 0x80 字节）只看标签；整文件时要真走得通压缩段链"""
    if bytes(data[:4]) != TAG: return False
    return len(data) <= 0x80 or chain(data) is not None


def members(d, oodle=None):
    """→ [(名字, 包头 + 解开的包内容)]；块是 Oodle 压缩的，用 oodle(压缩字节, 原长)（游戏自带解码器）解"""
    c = chain(d)
    if c is None: raise ValueError('UE3 式包：压缩段链走不到文件尾')
    if oodle is None: raise RuntimeError('UE3 式包的块要 Oodle 解码器')
    hl, _, segs = c; out = [bytes(d[:hl])]
    for q, bl in segs:
        for cl, ul in bl:
            b = oodle(bytes(d[q:q + cl]), ul)
            if b is None or len(b) != ul: raise ValueError(f'UE3 式包：{q:#x} 处的块解出 {len(b) if b else 0} 字节，要 {ul}')
            out.append(b); q += cl
    return [('ue3pkg', b''.join(out))]


def head_says(h):
    """文件头 → 像不像 UE3 式包：包标签 + 其后 4 字节当 int32 ≥ 0（UE3 版本号 / 段头块长；UE4 的 .uasset 同标签，这里是负的旧版本号）"""
    return len(h) >= 8 and bytes(h[:4]) == TAG and struct.unpack_from('<i', h, 4)[0] >= 0


def need(dirs):
    """RomFS / 追加内容目录里第一个走得通压缩段链的 UE3 式包 → 相对路径；没有 → None（只读段头与块表，见 chain_file）"""
    import os, sys
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'nvn', 'tools')); import romfs_list
    for d in dirs:
        if not romfs_list.is_dir(d): continue
        for e in romfs_list.heads(d).files():
            if e.error is not None or not head_says(e.head or b''): continue
            with romfs_list.open_file(e.path) as f:
                if chain_file(f, e.size): return e.rel
    return None


if __name__ == '__main__':   # ue3pkg.py need <目录>…：有按块压缩的 UE3 式包（块要游戏自带 Oodle 解码器）→ 打印第一个、退 0；没有退 1；判不了退 2（pack/decoder_need.sh、pack/stage_extract.sh 进键用）
    import sys
    if len(sys.argv) < 3 or sys.argv[1] != 'need': print('用法：ue3pkg.py need <目录>…', file=sys.stderr); sys.exit(2)
    try: r = need(sys.argv[2:])
    except Exception as e: print(f'ue3pkg need 失败：{type(e).__name__}: {e}', file=sys.stderr); sys.exit(2)   # 判不了 ≠ 没有：调用方按退出码分（pack/stage_extract.sh 进键）
    if r: print(f'{r}：UE3 式包按块压缩（Oodle，要游戏自带解码器）')
    sys.exit(0 if r else 1)
