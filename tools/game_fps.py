#!/usr/bin/env python3
# 游戏自己要的帧率（10-21 维护者 拍板：帧率口径 = 游戏请求的交换间隔，零配置不查表）：从 host.log 里帧率能耗线打的「帧节拍」行取
#   格式：[gal] 帧节拍：交换间隔 <N>，每帧 <ms> ms（<fps> 帧/秒）——生效的交换间隔每变一次打一行，取最后一行；N = 0 = 游戏关了垂直同步（不限）→ 按 60 判。
#   取不到 → 按 60 判，ok = False（调用方据此判红并写明「取不到帧节拍」）。
#   帧率真值表（10-26 维护者定）：host.log「程序号」在 tools/fps_truth.tsv 里有行，就以表里的目标帧率为准。表由 Ryujinx 关垂直同步实测生成
#   （compat/truth/run_fps.sh + tools/fps_truth.py），不按款手写。这样分得出「游戏声明间隔 1 但自己限到 30」（010074F013262000）和「我方慢到 30」：只看上屏间隔分不出（3848fe787 已撤）。
#   帧率表优先于真值表（10-26 维护者定）：包里带了 60 帧表（runtime/fps，host.log「帧率表 …：出图间隔放开」），目标就是 60——
#   真值表量的是游戏原生帧率（如010074F013262000 原生 30），表把它放开到 60 后再按原生判会把「没跑到 60」判成绿。没带表才回到真值表。
# 用法：python3 tools/game_fps.py <局目录或 host.log>   → 打印「<fps>\t<说明>」，取不到退出 1
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fps_truth, ab_span
RE = re.compile(r'帧节拍：交换间隔 (\d+)，每帧 ([0-9.]+) ms（([0-9.]+) 帧/秒）')
PID = re.compile(r'程序号 ([0-9a-fA-F]{16})')
RE_F = re.compile(r'帧节拍：交换间隔 (\d+)，每帧 ([0-9.]+) ms（([0-9.]+) 帧/秒） frame=(\d+)')   # 宿主 12-17 起行尾带起始帧号（直连 host_adapt.m ft_pace）
HB = re.compile(r'\[心跳\] 帧 (\d+)')

def majority(hl):
    """游戏来回切交换间隔时（12-17 真机：整局 1 / 2 交替约 30 行）按 MARK 之后各间隔实际持续的帧数取占多数的那个（并列取较大的间隔）：
    取最后一行等于掷硬币，同款分配闸门上限在 2048 / 4096 B 之间跳。要每一行都带 frame=（旧包没有 → None，回到取最后一行）；
    MARK 之后没有帧（没 MARK 取整局）。返回 (间隔, 每帧 ms, 帧率, {间隔: 帧数}) 或 None"""
    rows = RE_F.findall(hl)
    if not rows or len(rows) != len(RE.findall(hl)): return None
    mark = ab_span.frames_mark(hl)[0] or 0
    hb = [int(x) for x in HB.findall(hl)]; end = max([hb[-1] if hb else 0] + [int(r[3]) for r in rows])
    cnt = {}
    for i, (n, ms, fps, f0) in enumerate(rows):
        a = max(int(f0), mark + 1); b = int(rows[i + 1][3]) if i + 1 < len(rows) else end + 1
        if b > a: cnt[n] = cnt.get(n, 0) + b - a
    if not cnt: return None
    best = max(cnt, key=lambda k: (cnt[k], int(k)))
    ms, fps = next((r[1], r[2]) for r in rows if r[0] == best)
    return best, ms, fps, cnt
FT = re.compile(r'帧率表 (\S+)：(?:60 帧开；)?出图间隔放开')   # 宿主现行格式「帧率表 <路径>：60 帧开；出图间隔放开…」（runtime/src/fps.c）；10-29 之前只认旧格式，带表的款从没按 60 判

def target(hl):
    """hl = host.log 全文 → (目标帧率, 说明, 取到没有)。MARK 后改出帧状态的段（逻辑速度同局 A/B，tools/ab_span.py）里切 60 帧打的帧节拍行不算"""
    hl = ab_span.strip(hl or '')
    m = RE.findall(hl)
    if not m: return 60.0, '取不到帧节拍（host.log 没有「帧节拍：交换间隔」行），按 60 帧/秒判', False
    n, ms, fps = m[-1]; maj = majority(hl); why = ''
    if maj:
        n, ms, fps, cnt = maj
        if len(cnt) > 1: why = '；MARK 后按帧数占多数：' + ' / '.join(f'间隔 {k} {v} 帧' for k, v in sorted(cnt.items(), key=lambda kv: int(kv[0])))
    ft = FT.search(hl)
    if ft: return 60.0, f'包里带的帧率表 {os.path.basename(ft.group(1))} 放开了出图间隔（runtime/fps，优先于真值表），按 60 帧/秒判', True
    p = PID.search(hl); t = fps_truth.load().get(p.group(1).lower()) if p else None
    if t: return float(t['目标帧率']), f'帧率真值表：Ryujinx 关垂直同步实测中位 {t["实测中位帧率"]} 帧（GPU 队列 {t["GPU队列中位%"]}%，{t["证据"]}），按 {t["目标帧率"]} 帧/秒判；游戏请求交换间隔 {n}', True
    if int(n) == 0: return 60.0, '游戏关了垂直同步（交换间隔 0），按 60 帧/秒判', True
    return float(fps), f'游戏请求交换间隔 {n}（{float(fps):g} 帧/秒{why}）', True

def of_dir(o):
    p = o if os.path.isfile(o) else os.path.join(o, 'host.log')
    try: return target(open(p, errors='replace').read())
    except OSError: return target('')

if __name__ == '__main__':
    f, why, ok = of_dir(sys.argv[1]); print(f'{f:g}\t{why}'); sys.exit(0 if ok else 1)
