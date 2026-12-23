#!/usr/bin/env python3
"""安卓门禁子步并行（android/tools/gate_step.sh s2a_gate_par_*，12-12）。期望按构造手写：
① 4 个子步、并发 4、键全可并行 → 4 个同时在跑：每个子步起来先写「起」标记，再等 4 个标记到齐（最多 120 秒，到齐即走）才退；
  4 个都等到 = 真并行（串行时第一个永远等不到别人）。不看墙钟（12-17：门禁机负载约 31 时墙钟 3.23 秒超 2.5 秒上限误红）
② 6 个各睡 1 秒的子步、并发 2 → 同时在跑的最多 2 个，墙钟 ≥ 2.9 秒
③ 同一脚本的两个子步（同道）→ 时间段不重叠
④ 并行里一个子步红（rc 7）：整体退出码 7、它的红行摘要在、别的子步照跑；每个子步的输出整段连续不交错
⑤ GATE_ONLY 混了不可并行的键 → 串行：4 个子步各自记的起止时间两两不重叠（不看墙钟）
⑥ test.sh 的样子：子步在子进程里后台起、子进程靠 EXIT trap 等待，外层 gate.sh 汇总 → 外层拿到红与全部标记，两个睡子步同时在跑（同 ① 的到齐判法）
⑦ s2a_gate_par_n：峰值 1 MB → min(核, 上限)；峰值 10^9 MB → 1；峰值 0 → 1；核 3 上限 8 → 3"""
import os
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HELPER = ROOT / 'android/tools/gate_step.sh'
HEAD = r'''set -euo pipefail
source "$HELPER"
s2a_gate_init
trap 's2a_gate_finish $?' EXIT
'''


def run(body, env, d):
    t0 = time.monotonic()
    r = subprocess.run(['bash', '-c', HEAD + body], text=True, capture_output=True, cwd=d,
                       env=dict(os.environ, HELPER=str(HELPER), D=d, **env))
    return r, time.monotonic() - t0


def spans(d):
    """每个子步写 <名>.span：「开始 结束」（单调钟，python 写）"""
    out = {}
    for p in Path(d).glob('*.span'):
        a, b = p.read_text().split()
        out[p.stem] = (float(a), float(b))
    return out


SLEEPER = 'import sys, time; a = time.monotonic(); time.sleep(float(sys.argv[2])); b = time.monotonic(); open(sys.argv[1] + ".span", "w").write(f"{a} {b}")'
# 到齐子步：写 <名>.up，等 D 下 <前缀>*.up 到齐 <数> 个（最多 120 秒，到齐即走），把看到的个数写进 <名>.saw
BARRIER = ('import sys, time, glob, os; n, pre, k = sys.argv[1], sys.argv[2], int(sys.argv[3]); open(n + ".up", "w").close()\n'
           'end = time.monotonic() + 120\n'
           'while len(glob.glob(pre + "*.up")) < k and time.monotonic() < end: time.sleep(0.02)\n'
           'open(n + ".saw", "w").write(str(len(glob.glob(pre + "*.up"))))')


def saw(d):
    return {p.stem: int(p.read_text()) for p in Path(d).glob('*.saw')}


def overlaps(sp):
    v = sorted(sp.values())
    return [(a, b) for (a, b), (c, _) in zip(v, v[1:]) if c < b - 0.01]


PAR = {'GATE_ONLY': 'replay', 'S2A_GATE_PAR_KEYS': 'replay'}


class GateStepPar(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp()
        Path(self.d, 'sl.py').write_text(SLEEPER)
        Path(self.d, 'sl2.py').write_text(SLEEPER)

    def steps(self, names, script='sl.py', sec=1):
        return ''.join(f'S2A_GATE_PAR_N=$N s2a_gate_step python3 "$D/{script}" "$D/{n}" {sec}\n' for n in names)

    def per_script(self, names, sec=1):   # 各用各的脚本（同一脚本按设计同道串行，见 ③）
        for x in names:
            Path(self.d, f'sl_{x}.py').write_text(SLEEPER)
        return ''.join(f'S2A_GATE_PAR_N=$N s2a_gate_step python3 "$D/sl_{x}.py" "$D/{x}" {sec}\n' for x in names)

    def barrier(self, names, pre):   # 各用各的脚本（同一脚本同道串行），全部等同一组到齐
        for x in names:
            Path(self.d, f'bar_{x}.py').write_text(BARRIER)
        return ''.join(f'S2A_GATE_PAR_N=$N s2a_gate_step python3 "$D/bar_{x}.py" "$D/{x}" "$D/{pre}" {len(names)}\n' for x in names)

    def test_1_parallel(self):
        r, _ = run(self.barrier(['ga', 'gb', 'gc', 'gd'], 'g'), dict(PAR, N='4'), self.d)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(saw(self.d), {'ga': 4, 'gb': 4, 'gc': 4, 'gd': 4})

    def test_2_cap(self):
        names = [f's{i}' for i in range(6)]
        body = ''.join(f'S2A_GATE_PAR_N=2 s2a_gate_step python3 "$D/{"sl.py" if i % 2 else "sl2.py"}" "$D/s{i}" 1\n' for i in range(6))
        r, t = run(body, PAR, self.d)
        self.assertEqual(r.returncode, 0, r.stderr)
        sp = spans(self.d); self.assertEqual(sorted(sp), names)
        pts = sorted([(a, 1) for a, b in sp.values()] + [(b, -1) for a, b in sp.values()], key=lambda x: (x[0], x[1]))
        cur = mx = 0
        for _, v in pts:
            cur += v; mx = max(mx, cur)
        self.assertLessEqual(mx, 2); self.assertGreaterEqual(t, 2.9)

    def test_3_same_lane_serial(self):
        r, _ = run(self.steps(['x', 'y'], script='sl.py', sec=0.7), dict(PAR, N='4'), self.d)
        self.assertEqual(r.returncode, 0, r.stderr)
        (a1, b1), (a2, b2) = sorted(spans(self.d).values())
        self.assertGreaterEqual(a2, b1 - 0.01)

    def test_4_red_and_no_interleave(self):
        body = ''.join(f'''S2A_GATE_PAR_N=4 s2a_gate_step bash -c 'for i in 1 2 3 4 5; do echo "{n}-$i"; sleep 0.1; done' \n''' for n in 'pqr')
        body += '''S2A_GATE_PAR_N=4 s2a_gate_step bash -c 'echo "【红】bad child"; exit 7'\n'''
        r, _ = run(body, PAR, self.d)
        self.assertEqual(r.returncode, 7, r.stderr)
        self.assertIn('✗ 子项 bash -c echo "【红】bad child"', r.stderr)
        lines = [l for l in r.stdout.splitlines() if l[:2] in ('p-', 'q-', 'r-')]
        self.assertEqual(len(lines), 15)
        for n in 'pqr':
            idx = [i for i, l in enumerate(lines) if l.startswith(n + '-')]
            self.assertEqual(idx, list(range(idx[0], idx[0] + 5)), r.stdout)

    def test_5_mixed_keys_serial(self):
        r, _ = run(self.per_script(['a', 'b', 'c', 'd'], sec=0.3), dict(PAR, N='4', GATE_ONLY='replay app'), self.d)
        self.assertEqual(r.returncode, 0, r.stderr)
        sp = spans(self.d); self.assertEqual(sorted(sp), ['a', 'b', 'c', 'd']); self.assertEqual(overlaps(sp), [])

    def test_6_child_process_like_test_sh(self):
        Path(self.d, 'child.sh').write_text('''set -euo pipefail
source "$HELPER"
trap '! type s2a_gate_par_wait > /dev/null 2>&1 || s2a_gate_par_wait' EXIT
S2A_GATE_PAR_N=4
s2a_gate_step python3 "$D/bar_c1.py" "$D/c1" "$D/c" 2
s2a_gate_step python3 "$D/bar_c2.py" "$D/c2" "$D/c" 2
s2a_gate_step bash -c 'sleep 0.5; echo "【红】late red"; exit 5'
''')
        Path(self.d, 'bar_c1.py').write_text(BARRIER); Path(self.d, 'bar_c2.py').write_text(BARRIER)
        r, _ = run('bash "$D/child.sh"\n', PAR, self.d)
        self.assertEqual(r.returncode, 5, r.stderr)
        self.assertEqual(saw(self.d), {'c1': 2, 'c2': 2})
        self.assertIn('late red', r.stderr)

    def test_7_par_n(self):
        def n(*a):
            return subprocess.run(['bash', '-c', 'source "$1"; s2a_gate_par_n "$2" "$3" "$4"', 'x', str(HELPER), *map(str, a)],
                                  text=True, capture_output=True).stdout.strip()
        self.assertEqual(n(8, 8, 1), '8'); self.assertEqual(n(3, 8, 1), '3'); self.assertEqual(n(16, 8, 1), '8')
        self.assertEqual(n(8, 8, 10 ** 9), '1'); self.assertEqual(n(8, 8, 0), '1')


if __name__ == '__main__':
    unittest.main()
