#!/usr/bin/env python3
"""随包管线的目标推导（pack/orch/oneclick_win.py mac_targets）：出包机不是 Mac 时没有本机 GPU 可探测，
   按目标表（pack/pso_targets.tsv）取 macOS 最新一个大版本的全部「出」架构。
期望手写（表是造的真格式）：
① 只取最新大版本：表里有 26 / 27，取 27；26 的架构不进来
② 只取「出」行：状态列以「拒：」开头的架构一律不进（工具链出不来）
③ 结果按架构名排序、去重；同版本的重复行只算一次
④ 负对照：表里 macOS 一行「出」都没有 → (None, [])；表不存在 → (None, [])
⑤ 平台列不是 macos 的行不进来（ios 的同名架构不串）
"""
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))   # pack/orch：discover -s pack/orch/tests 时也能 import
import oneclick_win  # noqa: E402


def negctl(case):
    """反证那段的输出包进负对照标记（tools/test_wired_lint.py：门禁红步摘要据此剔除按设计红出的行）"""
    print('【负对照开始】', flush=True)
    case.addCleanup(print, '【负对照结束】', flush=True)


TABLE = """# 出包目标表（唯一一处）：每行一个（平台, 系统大版本, GPU 架构），管线归档 / 函数体动态库按行出。新增系统版本、新机型只改这里。
# 列：平台\t系统大版本\tGPU 架构\tMetal\t状态
macos\t15\tapplegpu_g15d\t3\t出
macos\t26\tapplegpu_g15g\t4\t出
macos\t27\tapplegpu_g18g\t4\t出
macos\t27\tapplegpu_g16s\t4\t出
macos\t27\tapplegpu_g13c\t4\t拒：工具链拒绝（Xcode 27.1 没有这个架构的翻译器）：No available translator
macos\t27\tapplegpu_g17d\t4\t拒：无此组合（这块芯片随更新的系统发布）：Architectures not supported
macos\t27\tapplegpu_g18g\t4\t出
ios\t27\tapplegpu_g16s\t4\t出
"""


class MacTargets(unittest.TestCase):

    def run_with(self, text):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "pack").mkdir()
            if text is not None:
                (root / "pack/pso_targets.tsv").write_text(text, encoding="utf-8")
            with mock.patch.object(oneclick_win, "R", root):
                return oneclick_win.mac_targets()

    def test_newest_version_only(self):
        major, archs = self.run_with(TABLE)
        self.assertEqual(major, 27)                                  # ①
        self.assertNotIn("applegpu_g15g", archs)                     # 26 档不进来

    def test_refused_rows_are_skipped(self):
        _, archs = self.run_with(TABLE)
        self.assertEqual(archs, ["applegpu_g16s", "applegpu_g18g"])   # ② ③ 拒的行剔除、重复行只算一次

    def test_no_macos_rows(self):
        negctl(self)   # 负对照
        self.assertEqual(self.run_with(TABLE.replace("macos\t", "windows\t")), (None, []))   # ④

    def test_missing_table(self):
        negctl(self)   # 负对照
        self.assertEqual(self.run_with(None), (None, []))             # ④

    def test_ios_rows_do_not_leak(self):
        major, archs = self.run_with(TABLE)
        self.assertEqual(sorted(set(archs)), archs)                   # ⑤ 排序且无重复
        self.assertEqual(len(archs), 2)


if __name__ == "__main__":
    unittest.main()
