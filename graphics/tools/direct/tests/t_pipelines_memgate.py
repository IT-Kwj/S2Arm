#!/usr/bin/env python3
# 门禁覆盖：graphics/tools/direct/cs_pipelines.py graphics/tools/direct/base_pipelines.py
# 管线出包按内存放行（cs_pipelines.MemGate，12-18：一款大型 3D 游戏 13 对大片元单份 2.2–3.9 GB，按核数并行时进程树 16.9 GB）。期望按构造写死：
#   ① 预算 1000 MB、12 线程、60 份小的（估 160）夹 4 份大的（估 600）：任一时刻在编估值之和 ≤ 1000，两份大的从不同时在编；
#   ② 单份估值 1500 超预算：照样编完，且它在编时没有别的份在编（独占）；
#   ③ 不饿死：大的（估 600）排在第 21 份（前 20 份小的已把预算占满）、后面 42 份小的，12 线程：大的开编前开过编的小份 ≤ 31（前 20 份 + 至多 11 个已领到活的线程）；
#      不给排头留位时小的会一直插队，大的拖到接近最后（约 60）；
#   ④ 实测超估值回写：估值由底数定的那份实测 900 → 底数抬到 900；由系数定的那份（0.5 MB 位码、估 起步系数 / 2）实测 3000 → 系数抬到 6000；
#      回写 <缓存>/mem_fit.json，同一缓存新开的放行读到 900 / 6000；文件里已有更高的值不被压低；
#   ⑤ run_tt 量到子孙进程：假工具（shell）起一个写满 300 MB 的子进程、等它退出 → 本线程峰值 ≥ 250 MB（进程本身只有几 MB）；
#   ⑦ 不越过排在前面、还开不了编的大份（直接问放行判定，不靠线程时序）：预算 1000，在编 480，依次排队 小A、大B（估 600）、小C：
#      此刻只放 A（C 若只给排头 A 留位，480+160+160 ≤ 1000 会越过 B）；A 开编后在编 640 → 都不放；在编 320 → 放 B；B 开编后在编 760 → 放 C
#      （③ 偶发红就是这个：负载高时几份同时编完，B 后面的小份越过 B，大的开编前开过编的小份到 37）
#   ⑥ 超时被整组杀的那份（上限改 1 秒、假工具睡 30 秒）→ 退 124、峰值记「量不到」（None），不拿它几 MB 的自身常驻去校估值。
import os, sys, tempfile, threading, time, json
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import cs_pipelines as cs

n = fail = 0
def ck(name, ok):
    global n, fail
    n += 1; fail += not ok; print(('✓ ' if ok else '✗ ') + name)

MB = 1048576
K0 = cs.FIT['base'][1]   # 起步系数（MB 每 MB 位码）：下面按它倒推「估值 est 对应多少位码」，期望不随系数取值变
def nbytes_for(est):   # 估值 est（> 底数 160）对应的位码字节
    return int(est / K0 * MB) + 1

def drive(gate, sizes, lanes, hold=0.02):
    """sizes 依次交给 lanes 个线程（按提交顺序领），每份编 hold 秒；→ 开编顺序 [(下标, 估值)]、在编估值之和的最高值、各份是否与别的份同时在编"""
    mu = threading.Lock(); live = {}; starts = []; most = [0.0]; overlap = {}
    nxt = [0]
    def worker():
        while True:
            with mu:
                i = nxt[0]; nxt[0] += 1
            if i >= len(sizes): return
            def body(i=i):
                e = gate.est(sizes[i])
                with mu:
                    starts.append((i, e)); live[i] = e; most[0] = max(most[0], sum(live.values()))
                    overlap[i] = len(live) > 1
                    for j in live: overlap[j] = overlap.get(j, False) or len(live) > 1
                time.sleep(hold)
                with mu: del live[i]
                cs._PEAK.mb = None
            gate.run(sizes[i], body)
    ts = [threading.Thread(target=worker) for _ in range(lanes)]
    for t in ts: t.start()
    for t in ts: t.join(30)
    return starts, most[0], overlap

g = cs.MemGate('base', budget=1000)
big = nbytes_for(600)
sizes = [0] * 60
for k in (5, 6, 30, 31): sizes[k] = big
starts, most, _ = drive(g, sizes, 12)
bigs = [i for i, _ in starts if sizes[i] == big]
# 两份大的同时在编 ⇔ 某时刻估值之和 ≥ 1200 > 1000，被「之和 ≤ 1000」覆盖；单独再核一次大份的估值确是 600
ck(f'① 60 份全编完 {len(starts)}（期望 60）、在编估值之和最高 {most:.0f}（期望 ≤ 1000）、大份估值 {g.est(big):.0f}（期望 600）',
   len(starts) == 60 and most <= 1000 and abs(g.est(big) - 600) < 1)

g = cs.MemGate('base', budget=1000)
huge = nbytes_for(1500)
sizes = [0] * 10 + [huge] + [0] * 10
starts, most, overlap = drive(g, sizes, 12)
ck(f'② 估值 {g.est(huge):.0f} 超预算 1000：编了 {"是" if any(i == 10 for i, _ in starts) else "否"}（期望是）、编时有别的份同时在编 {overlap.get(10)}（期望 False）',
   any(i == 10 for i, _ in starts) and overlap.get(10) is False)

g = cs.MemGate('base', budget=1000)
sizes = [0] * 20 + [big] + [0] * 42
starts, _, _ = drive(g, sizes, 12, hold=0.05)
pos = [i for i, _ in starts].index(20)
ck(f'③ 大的开编前开过编的小份 {pos}（期望 ≤ 31，共 62 份小的）', pos <= 31)

with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    (d / 'mem_fit.json').write_text(json.dumps({'cs': {'floor': 777, 'k': 9999}}))   # 别的种类已有的值：不动
    g = cs.MemGate('base', d, budget=100000)
    def peak(mb):
        def f(): cs._PEAK.mb = mb
        return f
    g.run(0, peak(900))
    half = MB // 2
    e_half = g.est(half)
    g.run(half, peak(3000))
    fit = json.loads((d / 'mem_fit.json').read_text())
    g2 = cs.MemGate('base', d, budget=100000)
    (d / 'mem_fit.json').write_text(json.dumps({'base': {'floor': 2000, 'k': 6000}}))
    g3 = cs.MemGate('base', d, budget=100000); g3.run(0, peak(1500))   # 实测 1500 < 文件里 2000：估值 2000 不超，不写
    fit3 = json.loads((d / 'mem_fit.json').read_text())
    ck(f'④ 底数 {g.floor:.0f}（期望 900）、半 MB 那份估值 {e_half:.0f}（期望 {K0 / 2:.0f}）、系数 {g.k:.0f}（期望 6000）、'
       f'文件 base {fit.get("base")}（期望 900 / 6000）、cs 照旧 {fit.get("cs")}、新开读到 {g2.floor:.0f} / {g2.k:.0f}、更高的文件值保持 {fit3["base"]}',
       K0 / 2 < 3000 and g.floor == 900 and abs(e_half - K0 / 2) < 1 and abs(g.k - 6000) < 1 and fit['base'] == {'floor': 900, 'k': 6000}
       and fit['cs'] == {'floor': 777, 'k': 9999} and (g2.floor, round(g2.k)) == (900, 6000) and fit3['base'] == {'floor': 2000, 'k': 6000}
       and len(g.over) == 2 and any(x.startswith('【黄】') for x in g.line('t')))

    tool = d / 'tt'
    tool.write_text(f'#!/bin/sh\n"{sys.executable}" -c "b = bytearray(b\'\\\\x01\') * (300 << 20); print(len(b))"\nexit 0\n'); tool.chmod(0o755)
    rc, text = cs.run_tt([str(tool), 'x', str(d / 'x.mtl4-json'), '-o', 'out'], dict(os.environ), d / 'tt.log')
    pk = cs._PEAK.mb
    ck(f'⑤ 假工具退出 {rc}（期望 0）、子进程写了 {text.strip()} 字节、本线程峰值 {pk and round(pk)} MB（期望 ≥ 250）', rc == 0 and pk is not None and pk >= 250)

    slow = d / 'slow'; slow.write_text('#!/bin/sh\nsleep 30\n'); slow.chmod(0o755)
    cs.TT_TIMEOUT = 1
    rc, _ = cs.run_tt([str(slow), 'x', str(d / 'slow.mtl4-json'), '-o', 'out'], dict(os.environ), d / 'slow.log')
    ck(f'⑥ 超时：退出 {rc}（期望 124）、峰值 {cs._PEAK.mb}（期望 None）', rc == 124 and cs._PEAK.mb is None)

g = cs.MemGate('base', budget=1000)   # 直接摆状态问放行判定：不靠线程唤醒先后（Linux 上唤醒按等待先后、几乎碰不到越位，Mac 高负载才露）
A, B, C = [160.0], [600.0], [160.0]
def at(used, live, q):
    g.used, g.live, g.queue = used, live, list(q)
    return ''.join(n for n, x in zip('ABC', (A, B, C)) if any(y is x for y in q) and g._ok(x, x[0]))
r1 = at(480, 3, (A, B, C)); r2 = at(640, 4, (B, C)); r3 = at(320, 2, (B, C)); r4 = at(760, 2, (C,))
g.used, g.live, g.queue = 0.0, 0, []
ck(f'⑦ 不越过排在前面的大份：此刻可开编 在编480排A大B小C→{r1 or "无"}（期望 A）、在编640排B小C→{r2 or "无"}（期望 无）、'
   f'在编320排B小C→{r3 or "无"}（期望 B）、在编760排C→{r4 or "无"}（期望 C）', (r1, r2, r3, r4) == ('A', '', 'B', 'C'))

print(f't_pipelines_memgate：{n} 项，失败 {fail}')
sys.exit(1 if fail else 0)
