#!/usr/bin/env python3
# Frostbite 数据卷 *.cas（frostbite_cas.py + nxsh_extract 接入）单测（12-21 #3315：一款大型体育游戏的着色器在 cas 里按块 Oodle 压缩，直连抽取原先 0 支）。
#   夹具按真卷量出的布局在本文件里手造（游戏文件不进公开仓）：块头 8 字节 {原长 u32 大端, 压缩码, 0x70 | 压缩长高 4 位, 压缩长低 16 位 u16 大端} + 压缩字节，
#   一份资源 = 连着的若干块；卷开头与资源之间夹不带块头的裸数据与零（真卷 cas_01 开头就是一段裸数据）。
#   游戏解码器换成替身：「压缩」= Oodle Kraken 块头 8C 0C + 逐字节异或 0x5A 再倒序（盲扫认不出、也不是 zlib），替身按同一规则还原。
#   期望值按构造定：着色器对 = 本文件造的控制段 + 机器码，键 = sha256(控制段 ‖ 机器码，控制段两段按 0 算) 前 16 位（hashlib 现算，不调被测实现）。
#   ① 两份资源、Oodle 块 / 不压缩块 / zlib 块混排、开头与中间夹裸数据、着色器跨块：cas_visit 抽出恰好这些键，替身被调的次数 = Oodle 块数
#   ② 负对照：同样的字节不叫 .cas（按普通文件盲扫）→ 只有整支落在单个不压缩 / zlib 块里的那几支（Oodle 块里的一支也没有）
#   ③ 分窗：每块一窗、重叠 0x2000（大于单支）→ 照样恰好这些键、不多（窗尾截断处「分表配对」配出的假键不收，下一窗开头完整再收）；
#   ④ 负对照：重叠 0 → 真键只剩不跨块的那些（按构造算出的集合）
#   ⑤ 替身解出长度不对：记「frostbite_cas 读不了」、不抛
#   ⑥ 叫 .cas 但不是块链（随机字节）：不认，cas_visit 返回 False，照旧按普通文件扫
#   ⑦ 大文件：认得出的 .cas 不再分段盲扫 zlib（big_split 判否）；同样字节叫 .bin 照旧分段（BIG 临时调小）
#   ⑧ need：有 Oodle 块的卷 → 报出相对路径；只有不压缩块的卷 → 不要解码器；命令行退出码 0 / 1
#   ⑨ 资源末块后紧跟一个块头像样、解码器判损坏的块（卷里旧数据，真卷有）：按裸数据收、其余照抽；负对照：它后面接着一个块（两块连得上）→ 报读不了
# 用法：t_frostbite_cas.py [shbake 目录]；退出 0 = 全过
import sys, os, struct, hashlib, random, collections, tempfile, zlib, subprocess
sys.dont_write_bytecode = True
D = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, os.path.abspath(D)); import nxsh_extract as X, frostbite_cas as FC
fail = 0
def check(ok, what):
    global fail
    print(('✓ ' if ok else '✗ ') + what); fail += 0 if ok else 1
rnd = random.Random(1221)
NOP, EXIT = 0x50b0000000070f00, 0xe30000000007000f
def shader(stage):
    """→ (控制段, 机器码)：机器码带 78563412 头、+0x30 记阶段号；控制段 +0x700 记机器码长（同 t_ue3pkg 的造法）"""
    body = [rnd.getrandbits(64) for _ in range(rnd.randint(4, 12))] + [EXIT, NOP]
    hdr = bytearray(0x80); hdr[:4] = bytes.fromhex('78563412'); struct.pack_into('<I', hdr, 0x30, {'vs': 1, 'ps': 5}[stage] << 10)
    code = bytes(hdr) + struct.pack(f'<{len(body)}Q', *body)
    ctl = bytearray(rnd.randbytes(0x880)); ctl[:8] = bytes.fromhex('3412769801000000')
    struct.pack_into('<I', ctl, 0x20, 0x880); struct.pack_into('<II', ctl, 0x700, len(code), len(code)); struct.pack_into('<3I', ctl, 0x748, 0, 0, 0)
    return bytes(ctl), code
def key(ctl, code):   # 运行时键第 2 代：控制段 [0x790,0x798)、[0x7d0,0x7e8) 按 0 算（translator/nvn_key.py；这里按规则另写）
    z = bytearray(ctl); z[0x790:0x798] = bytes(8); z[0x7d0:0x7e8] = bytes(24)
    return hashlib.sha256(bytes(z) + code).hexdigest()[:16]
def squash(b): return b'\x8c\x0c' + bytes(x ^ 0x5A for x in reversed(b))   # 替身「压缩」：Oodle Kraken 块头 + 异或倒序
calls = []
STALE = b'\xde\xad'   # 载荷 8C 0C 之后是它的块：替身按游戏解码器判损坏（卷里旧数据恰好带像样的块头，见 ⑨）
def stub(b, n):
    if b[2:4] == STALE: raise ValueError('解码器判损坏')
    calls.append(len(b)); r = bytes(x ^ 0x5A for x in reversed(b[2:])); return r if len(r) == n else r[:n]
BS = 0x1000
def block(raw, how):
    c = squash(raw) if how == 'oodle' else zlib.compress(raw) if how == 'zlib' else raw
    return struct.pack('>IBBH', len(raw), 0x19 if how == 'oodle' else 0x02 if how == 'zlib' else 0, 0x70 | len(c) >> 16, len(c) & 0xFFFF) + c
def resource(shaders, pad):
    """几支着色器背靠背（夹随机字节）→ (原文, [各支在原文里的 (起, 止, 键)])"""
    b, spans = bytearray(rnd.randbytes(pad)), []
    for t, c in shaders:
        s = len(b); b += t + c; spans.append((s, len(b), key(t, c))); b += rnd.randbytes(rnd.randint(0x40, 0x300))
    return bytes(b), spans
STALE_BLK = struct.pack('>IBBH', BS, 0x19, 0x70, 0x44) + b'\x8c\x0c' + STALE + bytes(0x40)   # 块头像样、载荷开头是 Oodle 块头，替身判损坏
def volume(res, kinds, stale=None):
    """卷字节：开头一段裸数据（真卷 cas_01 同样）+ 各资源按 BS 切块（种类按 kinds 轮换）+ 资源之间夹裸数据与零。
    stale = 'tail'：第一份资源末块之后紧跟一个解不开的块（其后是裸数据，链尾）；'mid'：同一个块之后再接一个不压缩块（两块连得上）"""
    out = bytearray(b'RIFF' + rnd.randbytes(0x333)); n = {'oodle': 0, 'raw': 0, 'zlib': 0}; k = 0; KIND.clear()
    for r, body in enumerate(res):
        for i in range(0, len(body), BS):
            how = kinds[k % len(kinds)]; k += 1; n[how] += 1; KIND[r, i // BS] = how; out += block(body[i:i + BS], how)
        if stale and r == 0: out += STALE_BLK + (block(bytes(0x20), 'raw') if stale == 'mid' else b'')
        out += b'RIFF' + rnd.randbytes(0x155) + bytes(0x2b)
    return bytes(out), n
KIND = {}   # (资源号, 块号) → 种类：最近一次 volume() 造的卷
S = [shader(st) for st in ('vs', 'ps', 'vs', 'ps', 'ps', 'vs', 'vs', 'ps')]
R1, sp1 = resource(S[:5], 0x123); R2, sp2 = resource(S[5:], 0x77)
WANT = {k for _, _, k in sp1 + sp2}
vol, nk = volume((R1, R2), ('oodle', 'raw', 'oodle', 'zlib'))
# 盲扫只看得到整支落在单个不压缩块或单个 zlib 块里的着色器（块头把相邻块隔开；盲扫本来就解 zlib 流；Oodle 块里是压缩字节）
BLIND = {k for r, sp in enumerate((sp1, sp2)) for s, e, k in sp if s // BS == (e - 1) // BS and KIND[r, s // BS] in ('raw', 'zlib')}
X.pkz_oodle = stub
T = tempfile.mkdtemp(prefix='t_fbcas.')
def put(rel, data):
    p = os.path.join(T, rel); os.makedirs(os.path.dirname(p), exist_ok=True); open(p, 'wb').write(data); return p
def cas(rel, data, **kw):
    p = put(rel, data); rows, blobs, stat = [], {}, collections.Counter()
    hit = X.cas_visit(T, p, rows, blobs, stat)
    return hit, {r[0] for r in rows}, stat
# ---- ① ----
calls.clear(); hit, got, stat = cas('Data/sb/cas_01.cas', vol)
check(hit and got == WANT and len(calls) == nk['oodle'],
      f'① 两份资源 {len(R1) + len(R2)} 字节原文、块 {dict(nk)}、开头与中间夹裸数据：认出 {hit}，抽出 {len(got & WANT)}/{len(WANT)} 支、多出 {len(got - WANT)}，解码器调 {len(calls)} 次')
# ---- ② 负对照 ----
print('【负对照开始】', flush=True)   # 不叫 .cas：整卷按普通文件盲扫，压缩字节里扫不到任何一支
rows, blobs, st2 = [], {}, collections.Counter(); X.visit('Data/sb/cas_01.bin', vol, rows, blobs, st2); neg = {r[0] for r in rows}
print('【负对照结束】', flush=True)
check(neg & WANT == BLIND and BLIND != WANT, f'② 负对照：同样字节按普通文件盲扫 → 抽中真键 {len(neg & WANT)} 支（另有 {len(neg - WANT)} 条是跨块截断的假键），期望 = 整支落在单个不压缩 / zlib 块里的 {len(BLIND)} 支（全部 {len(WANT)}）')
# ---- ③ / ④ 分窗 ----
def crosses(spans):   # 跨块边界（BS 的倍数）的着色器：每块一窗、不重叠时拼不完整
    return {k for s, e, k in spans if s // BS != (e - 1) // BS}
lost = crosses(sp1) | crosses(sp2)
w0, o0 = FC.WIN, FC.OVL
FC.WIN, FC.OVL = 1, 0x2000
_, got3, _ = cas('Data/sb/cas_02.cas', vol)
check(got3 == WANT, f'③ 每块一窗、重叠 0x2000：抽出 {len(got3 & WANT)}/{len(WANT)} 支、多出 {len(got3 - WANT)}')
print('【负对照开始】', flush=True)
FC.WIN, FC.OVL = 1, 0
_, got4, _ = cas('Data/sb/cas_03.cas', vol)
print('【负对照结束】', flush=True)
FC.WIN, FC.OVL = w0, o0
check(lost and got4 & WANT == WANT - lost, f'④ 负对照：每块一窗、不重叠 → 抽出 {len(got4)} 支，期望 = 全部 {len(WANT)} − 跨块 {len(lost)} = {len(WANT - lost)}')
# ---- ⑤ 解出长度不对 ----
X.pkz_oodle = lambda b, n: stub(b, n)[:-1]
hit5, got5, st5 = cas('Data/sb/cas_04.cas', vol)
X.pkz_oodle = stub
check(hit5 and st5['frostbite_cas 读不了'] == 1, f'⑤ 解出长度不对：认出 {hit5}、「frostbite_cas 读不了」{st5["frostbite_cas 读不了"]} 次、抽出 {len(got5)} 支，不抛')
# ---- ⑥ 叫 .cas 但不是块链 ----
junk = bytes(rnd.randrange(0x80, 0x100) for _ in range(0x8000))   # 首字节都 ≥ 0x80：原长字段 > 1 << 24，一处块头都不像
hit6, got6, _ = cas('Data/sb/cas_05.cas', junk)
check(not hit6 and not got6, f'⑥ 随机字节叫 .cas：不认（cas_visit 返回 {hit6}），照旧按普通文件扫')
# ---- ⑦ 大文件不分段盲扫 ----
b0 = X.BIG; X.BIG = 0x1000
p7a = put('Data/sb/cas_06.cas', vol); p7b = put('Data/sb/cas_06.bin', vol)
s7a, s7b = X.big_split(p7a), X.big_split(p7b)
X.BIG = b0
check(not s7a and s7b, f'⑦ 超过 BIG：认得出的 .cas 不分段盲扫（big_split {s7a}），同样字节叫 .bin 照旧分段（{s7b}）')
# ---- ⑨ 链尾块解不开 ----
v9, _ = volume((R1, R2), ('oodle', 'raw', 'oodle', 'zlib'), stale='tail')
hit9, got9, st9 = cas('Data/sb/cas_09.cas', v9)
check(hit9 and got9 == WANT and st9['Frostbite cas 链尾块解不开（按裸数据）'] == 1 and st9['frostbite_cas 读不了'] == 0,
      f'⑨ 资源末块后紧跟一个解不开的块（其后是裸数据）：按裸数据收（{st9["Frostbite cas 链尾块解不开（按裸数据）"]} 次）、读不了 {st9["frostbite_cas 读不了"]} 次，抽出 {len(got9 & WANT)}/{len(WANT)} 支、多出 {len(got9 - WANT)}')
print('【负对照开始】', flush=True)   # 同一个块后面再接一个块（两块连得上）：是真块却解不开，不许悄悄当裸数据
v9b, _ = volume((R1, R2), ('oodle', 'raw', 'oodle', 'zlib'), stale='mid')
_, _, st9b = cas('Data/sb/cas_10.cas', v9b)
print('【负对照结束】', flush=True)
check(st9b['frostbite_cas 读不了'] == 1 and st9b['Frostbite cas 链尾块解不开（按裸数据）'] == 0,
      f'⑨ 负对照：解不开的块后面接着一个块（两块连得上）→ 报读不了（{st9b["frostbite_cas 读不了"]} 次），不按裸数据收（{st9b["Frostbite cas 链尾块解不开（按裸数据）"]} 次）')
# ---- ⑧ need ----
N1 = tempfile.mkdtemp(prefix='t_fbneed1.'); N2 = tempfile.mkdtemp(prefix='t_fbneed2.')
os.makedirs(os.path.join(N1, 'Data/sb')); open(os.path.join(N1, 'Data/sb/cas_01.cas'), 'wb').write(vol)
plain, _ = volume((R1,), ('raw',)); os.makedirs(os.path.join(N2, 'Data/sb')); open(os.path.join(N2, 'Data/sb/cas_01.cas'), 'wb').write(plain)
n1, n2 = FC.need([N1]), FC.need([N2])
cli = lambda d: subprocess.run([sys.executable, '-B', os.path.join(D, 'frostbite_cas.py'), 'need', d], capture_output=True).returncode
r1, r2 = cli(N1), cli(N2)
check(n1 == 'Data/sb/cas_01.cas' and n2 is None and (r1, r2) == (0, 1), f'⑧ need：有 Oodle 块 → {n1!r}、只有不压缩块 → {n2!r}；命令行退出码 {r1} / {r2}（期望 0 / 1）')
print('frostbite_cas 单测全过' if not fail else f'frostbite_cas 单测 {fail} 项不通')
sys.exit(1 if fail else 0)
