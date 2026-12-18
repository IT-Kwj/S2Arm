#!/usr/bin/env python3
"""Failure summaries must identify the failing child, not earlier red controls."""
import os
from pathlib import Path
import shutil
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HELPER = ROOT / 'android/tools/gate_step.sh'


class GateFailureSummaryTest(unittest.TestCase):
    def run_steps(self, failing):
        script = r'''set -euo pipefail
source "$1"
s2a_gate_init
trap 's2a_gate_finish $?' EXIT
s2a_gate_step bash -c 'echo "【红】earlier expected negative control"; exit 0'
s2a_gate_step bash -c "$2"
'''
        # 夹具里先跑一个按设计打【红】的负对照子项：这段运行期包进负对照标记（tools/test_wired_lint.py），判定在段外
        print('【负对照开始】', flush=True)
        try:
            return subprocess.run(['bash', '-c', script, 'fixture', str(HELPER), failing],
                                  text=True, capture_output=True)
        finally:
            print('【负对照结束】', flush=True)

    def test_first_red_of_failing_child_is_final_line_and_rc_is_preserved(self):
        result = self.run_steps('echo "【红】actual failing child" >&2; echo "【红】later detail"; echo "success-looking output"; exit 7')
        self.assertEqual(result.returncode, 7, result.stderr)
        self.assertEqual(result.stderr.splitlines()[-1], '【红】actual failing child')
        self.assertIn('earlier expected negative control', result.stdout)
        self.assertIn('success-looking output', result.stdout)

    def run_many(self, marker, env=None):
        # 12-02 跑完全部再汇总：两个失败子项之后还有一个成功子项，期望按构造手写——后面的照跑、两段证据都留、退出码取第一个失败子项
        script = r"""set -euo pipefail
source "$1"
s2a_gate_init
trap 's2a_gate_finish $?' EXIT
s2a_gate_step bash -c 'echo "【红】first failing child"; for i in $(seq 1 250); do echo "first line $i"; done; exit 7'
s2a_gate_step bash -c 'echo "【红】second failing child"; exit 3'
s2a_gate_step bash -c "touch $2"
"""
        return subprocess.run(['bash', '-c', script, 'fixture', str(HELPER), str(marker)], text=True, capture_output=True,
                              env=dict(os.environ, **(env or {})))

    def test_keeps_going_and_keeps_every_red_step_tail(self):
        with tempfile.TemporaryDirectory() as d:
            marker = Path(d) / 'later_step_ran'
            result = self.run_many(marker)
            self.assertEqual(result.returncode, 7, result.stderr)
            self.assertTrue(marker.exists(), '第一个红之后的子项没跑')
            self.assertIn('✗ 子项 bash -c echo "【红】first failing child"', result.stderr)
            self.assertIn('✗ 子项 bash -c echo "【红】second failing child"', result.stderr)
            self.assertEqual(result.stderr.count('【子项输出末 200 行开始】'), 2)
            self.assertIn('first line 250', result.stderr)
            self.assertNotIn('first line 50\n', result.stderr)   # 只留末 200 行：第 51 行起

    def test_stop_first_restores_old_behaviour(self):
        with tempfile.TemporaryDirectory() as d:
            marker = Path(d) / 'later_step_ran'
            result = self.run_many(marker, {'S2A_GATE_STOP_FIRST': '1'})
            self.assertEqual(result.returncode, 7, result.stderr)
            self.assertFalse(marker.exists())
            self.assertNotIn('second failing child', result.stderr)

    def test_unmarked_failure_stays_red_and_includes_child_rc(self):
        result = self.run_steps('echo "compiler failed" >&2; exit 9')
        self.assertEqual(result.returncode, 9, result.stderr)
        self.assertIn('rc=9', result.stderr.splitlines()[-1])
        self.assertIn('compiler failed', result.stderr.splitlines()[-1])

    def test_failing_child_overrides_earlier_informational_note(self):
        # 11-07 gate-host：先有一条「仅 Linux 未运行」说明，之后视频工厂合同那一步 rc=75；摘要必须是 rc=75 那一步，不是说明
        script = r'''set -euo pipefail
source "$1"
s2a_gate_init
trap 's2a_gate_finish $?' EXIT
s2a_gate_note "W2 dispatch snapshot / record chain：未运行（仅 Linux 主机 libvulkan.so.1 组件测试）"
s2a_gate_step bash -c 'echo "PASS earlier"; echo "missing repository-pinned .NET SDK" >&2; exit 75'
s2a_gate_note "later informational note"
'''
        result = subprocess.run(['bash', '-c', script, 'fixture', str(HELPER)], text=True, capture_output=True)
        self.assertEqual(result.returncode, 75, result.stderr)
        last = result.stderr.splitlines()[-1]
        self.assertIn('rc=75', last)
        self.assertIn('missing repository-pinned .NET SDK', last)
        self.assertNotIn('W2 dispatch', last)

    def test_note_alone_before_exit_stays_the_summary(self):
        script = r'''source "$1"; s2a_gate_init; trap 's2a_gate_finish $?' EXIT
s2a_gate_note "🔴 门禁找不到 JDK 17 的 javac"; exit 1'''
        result = subprocess.run(['bash', '-c', script, 'fixture', str(HELPER)], text=True, capture_output=True)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stderr.splitlines()[-1], '🔴 门禁找不到 JDK 17 的 javac')

    def test_runs_all_and_counts_steps(self):
        # 跑完全部再汇总（12-12）：一步失败、一步没登记子项键都不挡后面的步；汇总行报跑了几步、红几步，退出码取第一个失败子项的
        import tempfile, os
        with tempfile.TemporaryDirectory() as d:
            tsv = os.path.join(d, 'k.tsv')
            open(tsv, 'w').write('rule\tapp\tstep_ok\nrule\tapp\tstep_bad\n')
            script = ('set -euo pipefail; repo_dir=/nonexist; out=/nonexist2; source "$1"; s2a_gate_init; trap \'s2a_gate_finish $?\' EXIT; '
                      's2a_gate_keys_init "$2"; '
                      's2a_gate_step bash -c "echo step_ok"; s2a_gate_step bash -c "echo step_bad; exit 3"; '
                      's2a_gate_step bash -c "echo unreg_ran"; s2a_gate_step bash -c "echo step_ok again"')
            r = subprocess.run(['bash', '-c', script, 'fixture', str(HELPER), tsv], text=True, capture_output=True)
            self.assertEqual(r.returncode, 3, r.stderr)
            self.assertIn('unreg_ran', r.stdout)
            self.assertIn('step_ok again', r.stdout)
            self.assertIn('安卓单测汇总：跑了 4 步，红 2 步（退出码 3）', r.stdout)
            self.assertIn('✗ 子项键没登记：bash -c echo unreg_ran', r.stderr)
            r = subprocess.run(['bash', '-c', script, 'fixture', str(HELPER), tsv], text=True, capture_output=True,
                               env={**os.environ, 'S2A_GATE_STOP_FIRST': '1'})
            self.assertEqual(r.returncode, 3, r.stderr)
            self.assertNotIn('unreg_ran', r.stdout)
            self.assertIn('安卓单测汇总：跑了 2 步，红 1 步（退出码 3）', r.stdout)

    def test_long_timing_list_does_not_kill_the_summary(self):
        # 用时表远大于管道缓冲：取前 10 行不能让 sort 吃 SIGPIPE、整套以 141 退出丢掉汇总行（12-16）
        script = ('set -euo pipefail; source "$1"; s2a_gate_init; trap \'s2a_gate_finish $?\' EXIT; s2a_gate_step bash -c "echo ok"; '
                  'awk \'BEGIN { for (i = 0; i < 200000; i++) printf "%d\\tstep_%d\\n", i, i }\' >> "$S2A_GATE_SUMMARY_DIR/timings"')
        result = subprocess.run(['bash', '-c', script, 'fixture', str(HELPER)], text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = result.stdout.splitlines()
        top = lines[lines.index('子项用时前 10（秒）：') + 1:]
        self.assertEqual(top[:10], ['  %d\tstep_%d' % (i, i) for i in range(199999, 199989, -1)])
        self.assertEqual(top[10], '安卓单测汇总：跑了 1 步，红 0 步（退出码 0）')

    def test_success_has_no_failure_summary(self):
        script = 'set -euo pipefail; source "$1"; s2a_gate_init; trap \'s2a_gate_finish $?\' EXIT; s2a_gate_step bash -c "echo ok"'
        result = subprocess.run(['bash', '-c', script, 'fixture', str(HELPER)], text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        # 成功也打一行射程（跑了几步、红几步），在标准输出；标准错误保持为空
        #   计时取 $SECONDS 整秒差：echo 跨一个秒边界就记 1 秒（12-17 门禁机上记成 1 秒），同 test_each_child_is_timed… 给 1 秒余量
        lines = result.stdout.strip().splitlines()
        self.assertEqual(len(lines), 5, lines)
        self.assertEqual(lines[0], 'ok')
        self.assertIn(lines[1], ('子项 bash -c echo ok 0 秒', '子项 bash -c echo ok 1 秒'))
        self.assertEqual(lines[2], '子项用时前 10（秒）：')
        self.assertIn(lines[3], ('  0\tbash -c echo ok', '  1\tbash -c echo ok'))
        self.assertEqual(lines[3].split('\t')[0].strip(), lines[1].split()[-2], '用时表与子项行记的秒数要一致')
        self.assertEqual(lines[4], '安卓单测汇总：跑了 1 步，红 0 步（退出码 0）')
        self.assertEqual(result.stderr, '')

    def test_each_child_is_timed_and_slowest_listed_first(self):
        # 子项计时（12-15）：期望手写——睡 2 秒的子项记 2 秒、立刻返回的记 0 秒；结尾用时前 10 按秒数从大到小，慢的在前；标准错误仍为空
        #   计时取 $SECONDS 整秒差：跨一个秒边界就多记 1 秒（12-16 门禁机上 sleep 2 记成 3 秒），所以各给 1 秒余量、只断言范围与先后
        script = ('set -euo pipefail; source "$1"; s2a_gate_init; trap \'s2a_gate_finish $?\' EXIT; '
                  's2a_gate_step bash -c "true"; s2a_gate_step bash -c "sleep 2"')
        result = subprocess.run(['bash', '-c', script, 'fixture', str(HELPER)], text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = result.stdout.splitlines()
        took = {m.group(1): int(m.group(2)) for m in map(re.compile(r'子项 (bash -c .+) (\d+) 秒$').match, lines) if m}
        self.assertIn(took.get('bash -c true'), (0, 1), lines)
        self.assertIn(took.get('bash -c sleep 2'), (2, 3), lines)
        top = lines[lines.index('子项用时前 10（秒）：') + 1:][:2]
        self.assertEqual(top, ['  %d\tbash -c sleep 2' % took['bash -c sleep 2'], '  %d\tbash -c true' % took['bash -c true']])
        self.assertEqual(result.stderr, '')


if __name__ == '__main__':
    unittest.main()
