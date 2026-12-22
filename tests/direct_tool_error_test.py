#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""直连库工具出错的两层口径（12-21）单测：python3 tests/direct_tool_error_test.py
期望（按规则手写，不跑被测实现推算）：
  ① 一键出包（pack/orch/oneclick_win.py）读产物根降级表：tool_error 行 → (说明列, 玩家提示列)；只有 offline_zero（合法缺口）/ 没有表 → (None, None)；
     多个根按给的顺序找，第一个有的为准；整单退出码 TOOL_EXIT = 5；收尾行头工具出错打 🔴、否则 🟢
  ② 作业层（pack/jobs/ipa.py direct_tool_error）：结果事件带 direct_tool_error → 作业结果 directToolError = 原句、任务日志记一行；
     direct_tool_hint 补进 notes 且不重复（iPhone 已从降级表收过同一句）；事件里没有 → 结果原样、不记日志
  ③ Mac 准备（pack/jobs/build.py degrade_tool_error）：降级表 tool_error 行 → 说明列原句、记一行日志；只有 offline_zero → None
"""
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(REPO), str(REPO / "pack" / "jobs")]
from pack.orch import oneclick_win  # noqa: E402
import build  # noqa: E402
import ipa  # noqa: E402

HINT = "包已出好，可以玩；部分画面首次出现时可能卡一下，已自动记进诊断"
HEAD = "# 阶段\t类别\t处数\t玩家提示\t说明\n"


def table(d, name, kind, hint, note):
    (Path(d) / name).write_text(HEAD + f"extract\t{kind}\t1\t{hint}\t{note}\n", encoding="utf-8")


class FakeJob:
    def __init__(self):
        self.said = []

    def emit(self, kind, text, **_):
        self.said.append((kind, text))


class OneclickWin(unittest.TestCase):
    def test_tool_error_row(self):
        with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
            table(b, "degrade.direct.tsv", "tool_error", HINT, "直连库工具出错：MemoryError")
            self.assertEqual(oneclick_win.tool_error(a, b), ("直连库工具出错：MemoryError", HINT))   # 第一个根没有表，第二个有

    def test_legit_gap_is_not_tool_error(self):
        with tempfile.TemporaryDirectory() as a:
            table(a, "degrade.extract.tsv", "offline_zero", "这款的着色器没能提前编好，第一次进新场景会卡一下，遇到请反馈", "直连库失败：缺口")
            self.assertEqual(oneclick_win.tool_error(a), (None, None))
            self.assertEqual(oneclick_win.tool_error(None), (None, None))

    def test_exit_and_mark(self):
        self.assertEqual(oneclick_win.TOOL_EXIT, 5)
        self.assertEqual(oneclick_win.done_line("直连库工具出错：x"), "🔴")
        self.assertEqual(oneclick_win.done_line(None), "🟢")


class JobsLayer(unittest.TestCase):
    def test_result_carries_internal_failure(self):
        c = FakeJob()
        r = ipa.direct_tool_error(c, {"direct_tool_error": "直连库工具出错：MemoryError", "direct_tool_hint": HINT}, {"notes": [HINT]})
        self.assertEqual(r["directToolError"], "直连库工具出错：MemoryError")
        self.assertEqual(r["notes"], [HINT])                       # 已有同一句不重复
        self.assertEqual(len(c.said), 1)
        r2 = ipa.direct_tool_error(FakeJob(), {"direct_tool_error": "直连库工具出错：y", "direct_tool_hint": HINT}, {"target": "android"})
        self.assertEqual(r2["notes"], [HINT])                      # 安卓结果原来没有 notes：补上

    def test_no_tool_error_untouched(self):
        c = FakeJob()
        self.assertEqual(ipa.direct_tool_error(c, {"ok": True}, {"target": "android"}), {"target": "android"})
        self.assertEqual(c.said, [])

    def test_mac_prepare_reads_table(self):
        with tempfile.TemporaryDirectory() as a:
            table(a, "degrade.extract.tsv", "tool_error", HINT, "直连库工具出错：桩")
            c = FakeJob()
            self.assertEqual(build.degrade_tool_error(c, a), "直连库工具出错：桩")
            self.assertEqual(len(c.said), 1)
        with tempfile.TemporaryDirectory() as a:
            table(a, "degrade.extract.tsv", "offline_zero", "提示", "直连库失败：缺口")
            self.assertIsNone(build.degrade_tool_error(FakeJob(), a))


if __name__ == "__main__":
    unittest.main()
