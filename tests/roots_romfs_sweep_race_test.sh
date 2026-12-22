#!/bin/bash
# 门禁覆盖：pack/roots.sh pack/roots_cli.py pack/orch/roots.py
# RomFS 存储清扫与并行提交（审计 #1508 P1-108）单测：临时目录，秒级。bash tests/roots_romfs_sweep_race_test.sh
# 真因：清扫拍下「哪些身份有版本指向」的名单到删之间，并行阶段的提交把新身份收进存储、改名 .tmp → 正式名，名单里没有它就被当无主删掉，
#   现行 romfs 读不到。规则：清扫与收纳同一把提交锁（<产物根>/.<款>.commit.lock）串行。
# 直接核这条规则，不赌墙钟：每一处清扫（提交收尾的修剪、取现行的回收、单独调的 root_romfs_sweep）执行时，从另一个打开的句柄试拿这把内核锁，必须拿不到。
# 期望按规则手写：
#   ① 三处入口都清扫过（各至少 1 次）、每次清扫时锁都被占着（试拿 0 次成功）
#   ② 结果：没有版本指向的 orphan 删掉；现行 ui1 的 romfs 指向的新身份还在、内容 wide；之后再提交两笔，无主身份 0 个、现行 romfs 可读
# 负对照：pack/roots_cli.py sweep 去掉 roots.locked → ① 红（单独调的清扫试拿锁成功）
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); trap 'chmod -R u+w "$T" 2> /dev/null; rm -rf "$T"' EXIT
S2A_ROOTS=$T/roots S2A_ROOTS_SHARED=$T/shared S2A_ROOTS_PRIV=$T/priv python3 -B -I - "$H" <<'PY'
import os, sys
from pathlib import Path
H = Path(sys.argv[1]); sys.path[0] = str(H)
from pack.orch import roots as R
from pack.jobs import filelock
import importlib.util
spec = importlib.util.spec_from_file_location('roots_cli', H / 'pack/roots_cli.py'); cli = importlib.util.module_from_spec(spec)
sys.argv = [str(H / 'pack/roots_cli.py')]; spec.loader.exec_module(cli)
root = Path(os.environ['S2A_ROOTS']); bad = 0
def ck(name, ok, got):
    global bad
    print(('通 ' if ok else '不通 ') + f'{name}（真结果：{got}）'); bad |= not ok
seen = {'held': 0, 'free': 0, 'calls': []}
real_sweep = R.Roots.sweep
def probe(self, game):
    with open(self.path / f'.{game}.commit.lock', 'a+b') as f:
        try:
            filelock.try_lock(f); filelock.unlock(f); seen['free'] += 1
        except BlockingIOError:
            seen['held'] += 1
    return real_sweep(self, game)
R.Roots.sweep = probe
def commit(tag, write, own=False, replay=()):
    rs = R.Roots(root); tx = rs.begin('g', tag, own_romfs=own); write(tx.path); tx.commit(replay=replay); return rs
def lyt(text):
    def w(p):
        (p / 'romfs/Layout').mkdir(parents=True, exist_ok=True)
        x = p / 'romfs/Layout/x.bflyt'
        if x.exists(): x.unlink()
        x.write_text(text)
    return w
commit('s0', lyt('lyt')); seen['calls'].append('提交')
rs = R.Roots(root); a = rs.begin('g', 'rw1'); (a.path / 'rw.txt').write_text('rw')
b = rs.begin('g', 'ui1', own_romfs=True); lyt('wide')(b.path)
a.commit(replay=('rw.txt',)); b.commit(replay=('romfs',))
(root / '.romfs_store/g/orphan').mkdir()
os.environ['S2A_ROOT_GC_FORCE'] = '1'; R.Roots(root).gc('g'); seen['calls'].append('回收')
(root / '.romfs_store/g/orphan2').mkdir()
cli.main(['sweep', 'g']); seen['calls'].append('单独调')
ck('① 三处入口都清扫过、每次清扫时提交锁都被占着', seen['free'] == 0 and seen['held'] >= 3, f"清扫 {seen['held'] + seen['free']} 次，锁被占 {seen['held']} 次、试拿成功 {seen['free']} 次；入口 {'、'.join(seen['calls'])}")
cur = R.Roots(root).cur('g', pin=False); link = os.readlink(cur / 'romfs')
ck('② 无主的 orphan / orphan2 删掉；现行 = ui1、romfs 指向的新身份还在、内容 wide',
   cur.name == 'g@ui1' and not (root / '.romfs_store/g/orphan').exists() and not (root / '.romfs_store/g/orphan2').exists()
   and (cur / 'romfs/Layout/x.bflyt').read_text() == 'wide', f'{cur.name} → {link}')
commit('s2', lambda p: None); commit('s3', lambda p: None)
used = {os.readlink(v / 'romfs') for v in root.glob('g@*') if (v / 'romfs').is_symlink()}
orph = [d.name for d in (root / '.romfs_store/g').iterdir() if f'../.romfs_store/g/{d.name}' not in used]
cur = R.Roots(root).cur('g', pin=False)
ck('② 之后再提交两笔：无主身份 0 个、现行 romfs 可读', not orph and (cur / 'romfs/Layout/x.bflyt').read_text() == 'wide', f'无主 {orph}')
print('RomFS 清扫并行提交单测全过' if not bad else 'RomFS 清扫并行提交单测有不通'); sys.exit(bad)
PY
