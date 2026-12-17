#!/usr/bin/env python3
# UE3 式资源包（ue3pkg.py + nxsh_extract 接入）单测（12-17 #3288 / D-CQQF：0100F2200C984000 的 *_shaders.xxx 按块 Oodle 压缩，抽取原先 0 支）。
#   夹具按真包量出的布局在本文件里手造（游戏文件不进公开仓）：包头（首 4 字节包标签 9E2A83C1）+ 首尾相接的压缩段到文件尾，
#   段头 {标签, 块长, 压缩总长, 原文总长} + 每块 {压缩长, 原长} + 各块字节，字段宽 u64（这款）/ u32（经典 UE3）。
#   游戏解码器换成替身：「压缩」= Oodle Kraken 块头 8C 06 + 逐字节异或 0x5A 再倒序（盲扫认不出、也不是 zlib），替身按同一规则还原。
#   期望值按构造定：着色器对 = 本文件造的控制段 + 机器码，键 = sha256(控制段 ‖ 机器码，控制段两段按 0 算) 前 16 位（hashlib 现算，不调被测实现）。
#   ① u64 段、两段多块、着色器跨块边界：visit 抽出恰好这些键，替身被调的次数 = 块数
#   ② 负对照：同一个包，不解块（把 ue3pkg 从厂商归档里拿掉）→ 0 支
#   ③ u32 段：同样抽出恰好这些键
#   ④ 不压缩的 UE3 包（有包标签、没有走到文件尾的段链）：不认作压缩包，照旧盲扫抽出（原先能抽到的不变）
#   ⑤ 替身解出长度不对：记「ue3pkg 读不了」、0 支、不抛
#   ⑥ 段链差一个字节走不到文件尾：不认
#   ⑦ 大文件（big_split）：0x80 字节探头不认；按段头判，Oodle 包整读不分段，同布局非 Oodle / 不压缩的 UE3 包照旧分段扫（原先带标签一律整读，大纹理缓存吃内存）
#   ⑧ 没有包头、整文件就是压缩段：从 0 起认出、抽出恰好这些键
#   ⑨ 同布局但首块不是 Oodle 块头（同 0100D560102C8000 / 0100DE70085E8000 的纹理缓存 *.tfc）：不认、解码器一次不调
# 用法：t_ue3pkg.py [shbake 目录]；退出 0 = 全过
import sys, os, struct, hashlib, random, collections
sys.dont_write_bytecode = True
D = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, os.path.abspath(D)); import nxsh_extract as X, ue3pkg
fail = 0
def check(ok, what):
    global fail
    print(('✓ ' if ok else '✗ ') + what); fail += 0 if ok else 1
rnd = random.Random(1217)
NOP, EXIT = 0x50b0000000070f00, 0xe30000000007000f
def shader(stage):
    """→ (控制段, 机器码)：机器码带 78563412 头、+0x30 记阶段号；控制段 +0x700 记机器码长（同 t_vendor_arc 的造法）"""
    body = [rnd.getrandbits(64) for _ in range(rnd.randint(4, 12))] + [EXIT, NOP]
    hdr = bytearray(0x80); hdr[:4] = bytes.fromhex('78563412'); struct.pack_into('<I', hdr, 0x30, {'vs': 1, 'ps': 5}[stage] << 10)
    code = bytes(hdr) + struct.pack(f'<{len(body)}Q', *body)
    ctl = bytearray(rnd.randbytes(0x880)); ctl[:8] = bytes.fromhex('3412769801000000')
    struct.pack_into('<I', ctl, 0x20, 0x880); struct.pack_into('<II', ctl, 0x700, len(code), len(code)); struct.pack_into('<3I', ctl, 0x748, 0, 0, 0)
    return bytes(ctl), code
def key(ctl, code):   # 运行时键第 2 代：控制段 [0x790,0x798)、[0x7d0,0x7e8) 按 0 算（translator/nvn_key.py；这里按规则另写）
    z = bytearray(ctl); z[0x790:0x798] = bytes(8); z[0x7d0:0x7e8] = bytes(24)
    return hashlib.sha256(bytes(z) + code).hexdigest()[:16]
def squash(b, head=b'\x8c\x06'): return head + bytes(x ^ 0x5A for x in reversed(b))   # 替身「压缩」：Oodle Kraken 块头 + 异或倒序
calls = []
def stub(b, n):
    calls.append(len(b)); r = bytes(x ^ 0x5A for x in reversed(b[2:])); return r if len(r) == n else r[:n]
TAG = 0x9E2A83C1
def package(body, w=8, bs=0x1000, seg=0x2800, hdr_len=0x7e9, head=b'\x8c\x06'):
    """包头（包标签 + 杂字节）+ 把 body 按 seg 切段、段内按 bs 切块「压缩」→ 文件字节"""
    f = '<Q' if w == 8 else '<I'
    out = bytearray(struct.pack('<I', TAG) + rnd.randbytes(hdr_len - 4))
    for s in range(0, len(body), seg):
        part = body[s:s + seg]; blocks = [squash(part[i:i + bs], head) for i in range(0, len(part), bs)]
        h = b''.join(struct.pack(f, v) for v in (TAG, bs, sum(map(len, blocks)), len(part)))
        h += b''.join(struct.pack(f, len(c)) + struct.pack(f, len(part[i * bs:(i + 1) * bs])) for i, c in enumerate(blocks))
        out += h + b''.join(blocks)
    return bytes(out)
S = [shader(st) for st in ('vs', 'ps', 'vs', 'ps', 'ps', 'vs')]
body = bytearray(rnd.randbytes(0x300))
for t, c in S: body += t + c + rnd.randbytes(rnd.randint(0x40, 0x200))   # 机器码紧贴控制段后，scan_adj 正向配对
body = bytes(body)
WANT = {key(t, c) for t, c in S}
def run(name, data):
    rows, blobs, stat = [], {}, collections.Counter(); X.visit(name, data, rows, blobs, stat)
    return {r[0] for r in rows}, stat
X.pkz_oodle = stub
# ---- ① u64 段 ----
pk = package(body)
nblk = sum(-(-len(body[s:s + 0x2800]) // 0x1000) for s in range(0, len(body), 0x2800))
calls.clear(); got, stat = run('BGND_X_shaders.xxx', pk)
check(got == WANT and len(calls) == nblk, f'① u64 段（{len(body)} 字节原文、{-(-len(body) // 0x2800)} 段 {nblk} 块）：抽出 {len(got & WANT)}/{len(WANT)} 支、多出 {len(got - WANT)}，解码器调 {len(calls)} 次')
# ---- ② 负对照：不解块 ----
print('【负对照开始】', flush=True)   # 不解块时盲扫按设计扫不到任何一支
orig = X._vendor
X._vendor = lambda d: None if ue3pkg.recognize(d) else orig(d)
got_neg, _ = run('BGND_X_shaders.xxx', pk)
X._vendor = orig
print('【负对照结束】', flush=True)
check(not got_neg, f'② 负对照：同一个包不解块 → 抽出 {len(got_neg)} 支（期望 0）')
# ---- ③ u32 段 ----
calls.clear(); got, _ = run('a_shaders.xxx', package(body, w=4))
check(got == WANT, f'③ u32 段：抽出 {len(got & WANT)}/{len(WANT)} 支、多出 {len(got - WANT)}')
# ---- ④ 不压缩的 UE3 包 ----
plain = struct.pack('<I', TAG) + rnd.randbytes(0x100) + body
calls.clear(); got, stat = run('plain.upk', plain)
check(not ue3pkg.recognize(plain) and got == WANT and not calls, f'④ 不压缩的 UE3 包：不认作压缩包（解码器调 {len(calls)} 次），盲扫抽出 {len(got & WANT)}/{len(WANT)} 支')
# ---- ⑤ 解码器解出长度不对 ----
X.pkz_oodle = lambda b, n: bytes(n - 1)
got, stat = run('bad_shaders.xxx', pk)
X.pkz_oodle = stub
check(not got and stat['ue3pkg 读不了'] == 1, f'⑤ 解出长度不对：抽出 {len(got)} 支、「ue3pkg 读不了」{stat["ue3pkg 读不了"]} 次')
# ---- ⑥ 段链走不到文件尾 ----
check(not ue3pkg.recognize(pk + b'\0') and not ue3pkg.recognize(pk[:-1]), '⑥ 文件尾多 / 少一个字节：段链走不到文件尾，不认')
# ---- ⑦ big_split 探头 ----
import tempfile
X.BIG, big = 0x100, {}   # 大文件的界调小：夹具都算大文件，走 big_split（实际 128 MB）
with tempfile.TemporaryDirectory() as td:
    for nm, data in (('oodle', pk), ('other', package(body, head=b'\xf0\xff')), ('plain', plain)):
        fn = os.path.join(td, nm); open(fn, 'wb').write(data); big[nm] = X.big_split(fn)
X.BIG = 128 << 20
check(X._vendor(pk[:0x80]) is None and big == {'oodle': False, 'other': True, 'plain': True},
      f'⑦ 大文件：0x80 字节探头不认，big_split 按段头判——Oodle 包整读后解块（不分段），同布局非 Oodle / 不压缩的 UE3 包照旧分段扫（实 {big}）')
# ---- ⑧ 整文件就是压缩段（没有包头，同款 *.psf / *.tfc）----
bare = package(body)[0x7e9:]
calls.clear(); got, _ = run('x.tfc', bare)
check(ue3pkg.chain(bare)[0] == 0 and got == WANT and len(calls) == nblk, f'⑧ 没有包头、整文件是压缩段：从 0 起认出，抽出 {len(got & WANT)}/{len(WANT)} 支、多出 {len(got - WANT)}，解码器调 {len(calls)} 次')
# ---- ⑨ 首块不是 Oodle 块头 ----
other = package(body, head=b'\xf0\xff')
calls.clear(); got, stat = run('Lighting.tfc', other)
check(not ue3pkg.recognize(other) and not calls and not stat['ue3pkg 读不了'], f'⑨ 同布局、首块不是 Oodle 块头：不认作压缩包（解码器调 {len(calls)} 次、读不了 {stat["ue3pkg 读不了"]} 次）')
print('全过' if not fail else f'{fail} 项不过'); sys.exit(1 if fail else 0)
