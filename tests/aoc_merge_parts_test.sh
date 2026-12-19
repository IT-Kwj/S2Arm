#!/bin/bash
# 门禁只看：pack/stages/aoc.sh pack/orch/stages.py pack/roots.sh
# DLC-NODATA：逐份兜底解出的各份 aoc.tsv 合并时，同一序号几份都有，留最好的一份（解出数据 > 数据在、解不开 -2 > 没数据 -1），同级留第一份。
#   原先一律留第一份：只带清单的那份（-1）排在前面，带数据的那份被丢，玩家给了数据、包里却没有 → 游戏挂载 2002-1002 退局。
#   两处实现（命令行 pack/stages/aoc.sh aoc_merge_parts、编排层 pack/orch/stages.py Stages._aoc_merge_parts）用同一组夹具，期望手写：
#   序号 1：A 份 -1、B 份有数据 → 留 B 的行，aoc/1 是 B 的；序号 2：A 份有数据、B 份 -1 → 留 A；
#   序号 3：B 份 -2、C 份有数据 → 留 C；序号 4：A 份 -1、B 份 -2 → 留 B（-2）；序号 5：A、B 都 -1 → 留 A（同级留第一份）；表头带 why 列原样保留。
#   合并结果再过 pack/roots.sh root_aoc_note（出包完成行后缀）：逐份点名没解出数据的 DLC 与缺什么，-1 的补「游戏里当没装」
set -eu
R=$(cd "$(dirname "$0")/.." && pwd)
python3 - "$R" <<'PY'
import os, subprocess, sys, tempfile
from pathlib import Path
R = Path(sys.argv[1]); sys.path.insert(0, str(R))
H = 'idx\ttitle_id\tversion\tfiles\tbytes\twhy'
PARTS = {
    'A': ['1\t01\t0\t-1\t0\t不在', '2\t02\t0\t1\t5\t', '4\t04\t0\t-1\t0\t不在A', '5\t05\t0\t-1\t0\t先'],
    'B': ['1\t01\t0\t1\t7\t', '2\t02\t0\t-1\t0\t不在', '3\t03\t0\t-2\t0\t缺票据', '4\t04\t0\t-2\t0\t缺票据B', '5\t05\t0\t-1\t0\t后'],
    'C': ['3\t03\t0\t1\t9\t'],
}
WANT_TSV = H + '\n' + '1\t01\t0\t1\t7\t\n2\t02\t0\t1\t5\t\n3\t03\t0\t1\t9\t\n4\t04\t0\t-2\t0\t缺票据B\n5\t05\t0\t-1\t0\t先\n'
WANT_DIRS = {'1': 'B', '2': 'A', '3': 'C'}
checks = fails = 0
def check(ok, msg):
    global checks, fails
    checks += 1
    if not ok: fails += 1; print('✗', msg)
def fixture(t):
    parts = []
    for name, rows in PARTS.items():
        p = t / name; (p / 'aoc').mkdir(parents=True)
        (p / 'aoc.tsv').write_text(H + '\n' + ''.join(r + '\n' for r in rows), encoding='utf-8')
        (p / 'aoc.log').write_text(name + '\n', encoding='utf-8')
        for r in rows:
            c = r.split('\t')
            if c[3].isdecimal():
                (p / 'aoc' / c[0]).mkdir(); (p / 'aoc' / c[0] / 'from').write_text(name)
        parts.append(p)
    out = t / 'out'; out.mkdir(); return out, parts
def verify(tag, out):
    got = (out / 'aoc.tsv').read_text(encoding='utf-8')
    check(got == WANT_TSV, f'{tag} aoc.tsv：期望\n{WANT_TSV}读到\n{got}')
    dirs = {d.name: (d / 'from').read_text() for d in (out / 'aoc').iterdir()}
    check(dirs == WANT_DIRS, f'{tag} aoc/ 来源：期望 {WANT_DIRS} 读到 {dirs}')
with tempfile.TemporaryDirectory() as t:
    out, parts = fixture(Path(t))
    r = subprocess.run(['bash', '-c', 'source "$1"; shift; aoc_merge_parts "$@"', '_', str(R / 'pack/stages/aoc.sh'), str(out), *map(str, parts)], capture_output=True, text=True)
    check(r.returncode == 0, f'aoc.sh 退出码 {r.returncode}：{r.stderr}')
    verify('aoc.sh', out)
with tempfile.TemporaryDirectory() as t:
    out, parts = fixture(Path(t))
    from pack.orch import stages
    stages.Stages._aoc_merge_parts(out, parts)
    verify('stages.py', out)
    r = subprocess.run(['bash', '-c', 'source "$1"; root_aoc_note "$2"', '_', str(R / 'pack/roots.sh'), str(out)], capture_output=True, text=True)
    want = '；🟡 追加内容 04 没解出数据：缺票据B；🟡 追加内容 05 没解出数据：先，游戏里当没装'
    check(r.stdout == want, f'root_aoc_note：期望 {want} 读到 {r.stdout!r}')
print(f'{"✓" if not fails else "✗"} 追加内容分份合并：{checks - fails}/{checks} 项过')
sys.exit(1 if fails else 0)
PY
