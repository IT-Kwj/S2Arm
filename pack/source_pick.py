#!/usr/bin/env python3
"""从原件内容清单选这次要出的那一款（一键出包 Mac 的 pack/oneclick/oneclick.sh 与 Windows 的 pack/orch/oneclick_win.py 共用，规则只在这里）。
  source_pick.py <临时目录>   临时目录里：idx（「序号<TAB>文件」每行一个）、i<序号>.json（nx_unpack --inspect 输出）、读不出时的 stderr；环境 S2A_WANT_TID 指定程序号
  标准输出：程序号 / 名称 / 显示版本 / 说明行 / 选中的文件（每行一个）；判不出或不支持报红到标准错误、退 1"""
import json, os, sys
d = sys.argv[1]; files = dict(l.rstrip('\n').split('\t', 1) for l in open(os.path.join(d, 'idx')))
pk = []   # (文件, 包)
for i, f in files.items():
    p = os.path.join(d, f'i{i}.json')
    if os.path.exists(p):
        for x in json.load(open(p))['packages']: pk.append((f, x))
def why(i):
    """读取器没读出第 i 个文件的原因：stderr 里带【原因 …】的那行（只留说明），没有就取最后一行；Mac 一键出包存 e<序号>，手机与 Windows 存 i<序号>.err"""
    for n in (f'i{i}.err', f'e{i}'):
        try: ls = [l.strip() for l in open(os.path.join(d, n), encoding='utf-8', errors='replace') if l.strip()]
        except OSError: continue
        if ls: return next((l.split('】', 1)[1] for l in ls if l.startswith('【原因 ') and l.partition('】')[2]), ls[-1])[:300]
    return ''
bad = [(os.path.basename(f), why(i)) for i, f in files.items() if not os.path.exists(os.path.join(d, f'i{i}.json'))]
said = '；'.join(f'{n}：{w}' if w else n for n, w in bad[:3]) + (f' 等 {len(bad)} 个' if len(bad) > 3 else '')
bases = {x['baseId'] for _, x in pk if x['type'] == 'base'}
# 不止一个本体（10-26 #456：01006F8002326000文件夹里还带同系列独立小程序「小岛转移工具」，另一个本体程序号，原先整个拒掉）：
#   --title-id 指定就用它；没指定时主游戏的内容远大于同系列小工具——最大的本体内容至少是第二大的 4 倍才自动挑它、打一行黄字点名跳过的；
#   两款差不多大（两个不同游戏放一起）判不出，报红列出候选、请用 --title-id 指定（启动器按游戏号总会给）
want = os.environ.get('S2A_WANT_TID', '').upper()
size = {b: sum(x.get('contentBytes') or 0 for _, x in pk if x['baseId'] == b and x['type'] == 'base') for b in bases}
names = {b: next((x['name'] for _, x in pk if x['baseId'] == b and x['type'] == 'base'), '') for b in bases}
# 读出来了、却没有要的本体时，点名读出来的是什么（#3281：只放了更新的玩家原先只看到「0 款」，得出诊断包才知道缺本体）
def have(skip=()):
    kind = {'update': '更新', 'dlc': 'DLC', 'base': '本体'}; out = []
    for b in sorted({x['baseId'] for _, x in pk} - set(skip)):
        xs = [x for _, x in pk if x['baseId'] == b]; nm = next((x['name'] for x in xs if x.get('name')), '') or b
        ups = sorted({x.get('display') or str(x.get('version')) for x in xs if x['type'] == 'update'})
        parts = [f'更新（v{"、v".join(ups)}）'] if ups else []
        nd = sum(1 for x in xs if x['type'] == 'dlc'); parts += [f'DLC {nd} 个'] if nd else []
        parts += [kind.get(t, t) for t in sorted({x['type'] for x in xs} - {'update', 'dlc'})]
        out.append(f'{nm}（{b}）的{"、".join(parts)}')
    return '；'.join(out)
cand = '、'.join(f'{names[b] or "?"}（{b}，{size[b] / 1e9:.2f} GB）' for b in sorted(bases, key=lambda b: -size[b]))
if want:
    if want not in bases:
        print(f'🔴 指定的程序号 {want} 不在这些包里的本体中（有：{cand or "无"}）' + (f'；读出来的只有 {have(bases)}，缺游戏本体，请把本体放进同一个文件夹' if have(bases) else '') + (f'；读不出来的：{said}' if bad else ''), file=sys.stderr); sys.exit(1)   # 启动器总会给程序号，走的是这一句（#3191）
    tid = want
elif len(bases) == 1:
    tid = next(iter(bases))
elif len(bases) > 1:
    top = sorted(bases, key=lambda b: -size[b])
    if size[top[0]] > 0 and size[top[0]] >= 4 * size[top[1]]:
        tid = top[0]
        print(f'🟡 文件夹里有 {len(bases)} 个本体，按内容大小认 {names[tid] or tid}（{tid}）是主游戏，跳过：{"、".join(f"{names[b] or b}（{b}）" for b in top[1:])}；要出别的用 --title-id', file=sys.stderr)
    else:
        print(f'🔴 本体应恰好 1 款，实际 {len(bases)} 款，判不出哪个是主游戏（{cand}）：用 --title-id <程序号> 指定要出哪一款，或一个文件夹只放一个游戏的本体 + 更新 + DLC', file=sys.stderr); sys.exit(1)
else:
    if bad and not pk:   # 一个都没读出来：报读取器说的原因，不报「0 款」（D-DPDZ：容器格式不对被「一个文件夹只放一个游戏」盖住）
        print(f'🔴 安装包读不出来：{said}', file=sys.stderr); sys.exit(1)
    print(f'🔴 缺游戏本体：这个文件夹里只有 {have() or "读不出游戏内容的包"}，请把本体放进同一个文件夹' + (f'；另有读不出来的：{said}' if bad else ''), file=sys.stderr); sys.exit(1)
mine = [(f, x) for f, x in pk if x['baseId'] == tid]
base = next(x for _, x in mine if x['type'] == 'base')
upd = max((x['version'] for _, x in mine if x['type'] == 'update'), default=None)
# 真正跑的是最新更新里的程序（更新的 ExeFS 是完整的）：有的游戏本体 32 位、更新后 64 位（0100152000022000 1.0 AArch32 → 4.0.1 AArch64）；更新读不出（unknown）才看本体
isa = next((x['guestIsa'] for _, x in mine if x['type'] == 'update' and x['version'] == upd and x['guestIsa'] != 'unknown'), base['guestIsa'])
# 地址空间类型（--inspect 的 guestAddressSpace）取法同上；不是 1 / 3 的运行时没有布局，同 32 位程序一样拦（pack/jobs/library.py guest_32bit）。读不出（-1 / 旧读取器没这个字段）不拦
ast = next((x.get('guestAddressSpace', -1) for _, x in mine if x['type'] == 'update' and x['version'] == upd and 0 <= x.get('guestAddressSpace', -1) <= 7), base.get('guestAddressSpace', -1))
if isa == 'aarch32' or (ast >= 0 and ast not in (1, 3)):
    print(f'🔴 {base["name"]}：这款是 32 位游戏，目前不支持（指令集 {isa}，地址空间类型 {ast}）', file=sys.stderr); sys.exit(1)
if isa != 'aarch64':
    print(f'🔴 {base["name"]} 是 {isa} 程序，S2Arm 只跑 AArch64', file=sys.stderr); sys.exit(1)
disp = next((x['display'] for _, x in mine if x['type'] == 'update' and x['version'] == upd), base['display'])
other = sorted({x['baseId'] for _, x in pk} - {tid})
print(tid); print(base['name']); print(disp)
print(f'更新 {upd if upd is not None else "无"}，DLC {sum(1 for _, x in mine if x["type"] == "dlc")} 个' + (f'；别的游戏的更新 / DLC 不取：{" ".join(other)}' if other else ''))
for f in sorted({f for f, _ in mine}): print(f)
