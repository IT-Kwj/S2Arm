# UE3 式资源包（包标签 9E2A83C1，0100F2200C984000 的 *.xxx，着色器在 *_shaders.xxx 里）：nxsh_extract.visit 认出后把包内容解压成一份再走 visit。
#   12-17 #3288 / D-CQQF：这款 712 个 *_shaders.xxx 按块 Oodle Kraken 压缩（块头 8C 06，熵 7.99），抽取原先扫到的全是压缩字节、直连抽取 0 支。
# 布局：文件开头是不压缩的包头（首 4 字节即包标签），其后是首尾相接的压缩段，一直到文件尾。每段：
#   段头 {标签, 块长, 压缩总长, 原文总长}，紧跟每块一对 {压缩长, 原长}，再紧跟各块压缩字节；字段宽 u32（经典 UE3）或 u64（这款，标签高 32 位为 0）。
#   各段原文按顺序首尾相接 = 包头之后的包内容（段原文长 ≤ 块长 × 块数、块原长之和 = 段原文总长）。
# 只有从某个标签起能一段接一段恰好走到文件尾，才认作压缩包；不压缩的 UE3 包认不出，照旧走盲扫（原先能抽到的不变）。
# 块用游戏自带的 Oodle 解码器解（nxsh_extract.pkz_oodle，宿主工具模式，同 PKZ / UE pak）；解出长度不符或越界抛 ValueError。
import struct

TAG = b'\xc1\x83\x2a\x9e'
_W = ((4, '<I'), (8, '<Q'))   # 字段宽：u32 / u64


def _seg(d, p, w, f):
    """p 处一段 → (块列表 [(压缩长, 原长)], 段尾偏移)；不像一段返回 None"""
    n = len(d)
    if p + 4 * w > n: return None
    tag, bs, cs, us = struct.unpack_from('<' + f[1] * 4, d, p)
    if tag != 0x9E2A83C1 or not (0x1000 <= bs <= 1 << 24) or not (0 < cs <= n) or not (0 < us <= 1 << 31): return None
    nb = -(-us // bs); q = p + 4 * w
    if q + 2 * w * nb > n: return None
    bl = [struct.unpack_from('<' + f[1] * 2, d, q + 2 * w * i) for i in range(nb)]
    if sum(c for c, _ in bl) != cs or sum(u for _, u in bl) != us or any(not (0 < u <= bs) or c <= 0 for c, u in bl): return None
    e = q + 2 * w * nb + cs
    return (bl, q + 2 * w * nb, e) if e <= n else None


def chain(d):
    """→ (包头长, 字段宽, [(段数据起点, 块列表)])：从某个标签起一段接一段恰好走到文件尾；没有 → None"""
    if bytes(d[:4]) != TAG: return None
    s = d.find(TAG, 4)
    while s >= 0:
        for w, f in _W:
            p, segs = s, []
            while p < len(d):
                r = _seg(d, p, w, (w, 'I' if w == 4 else 'Q'))
                if not r: break
                segs.append((r[1], r[0])); p = r[2]
            if segs and p == len(d): return s, w, segs
        s = d.find(TAG, s + 1)
    return None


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
