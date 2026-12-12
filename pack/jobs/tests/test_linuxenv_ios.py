# SPDX-License-Identifier: Apache-2.0
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import linuxenv_ios as linuxenv


def negctl(case):
    """反证那段的输出包进负对照标记（tools/test_wired_lint.py：门禁红步摘要据此剔除按设计红出的行）"""
    print('【负对照开始】', flush=True)
    case.addCleanup(print, '【负对照结束】', flush=True)


class LinuxEnv(unittest.TestCase):
    def test_reports_missing_metal_and_shell_as_blocking(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            env = {"S2A_METAL_TOOLCHAIN": str(root / "metal"), "S2A_DARLING_INSTALL": str(root / "darling"), "S2A_FONTS": str(root / "fonts")}
            with mock.patch.dict(os.environ, env, clear=False):
                report = linuxenv.check({"targetDir": str(root), "shell": str(root / "Shell")})
            by_id = {item["id"]: item for item in report["checks"]}
            self.assertFalse(report["ready"])
            self.assertEqual(by_id["metal"]["status"], "missing")
            self.assertTrue(by_id["metal"]["blocking"])
            self.assertEqual(by_id["darling"]["status"], "missing")
            self.assertEqual(by_id["shell"]["status"], "missing")

    def test_accepts_a_complete_fake_layout(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "metal/bin").mkdir(parents=True)
            (root / "metal/bin/metal").write_bytes(b"\0metalfe-32023.921.6\0")   # 钉死资产 27A266a 的实测版本串
            (root / "metal/bin/air-lld").write_bytes(b"\0metalfe-32023.921.6\0")
            (root / "shell/root").mkdir(parents=True)
            (root / "shell/manifest.json").write_text("{}", encoding="utf-8")
            (root / "fonts").mkdir()
            for i in range(7):
                (root / f"fonts/{i}.bfttf").write_bytes(b"x")
            (root / "darling/bin").mkdir(parents=True)
            (root / "darling/bin/darling-run").write_text("", encoding="utf-8")
            (root / "darling/libexec/darling").mkdir(parents=True)
            env = {"S2A_METAL_TOOLCHAIN": str(root / "metal"), "S2A_DARLING_INSTALL": str(root / "darling"), "S2A_FONTS": str(root / "fonts")}
            # 宿主钉成 x86_64 Linux：这条核「齐全布局判就绪」，不随跑单测的机器（Mac 门禁 / CI）变成宿主不符
            with mock.patch.dict(os.environ, env, clear=False), \
                 mock.patch.object(linuxenv.platform, "system", return_value="Linux"), \
                 mock.patch.object(linuxenv.platform, "machine", return_value="x86_64"):
                report = linuxenv.check({"targetDir": str(root), "shell": str(root / "shell")})
            by_id = {item["id"]: item for item in report["checks"]}
            self.assertEqual(by_id["metal"]["status"], "ok")
            self.assertEqual(by_id["shell"]["status"], "ok")
            self.assertEqual(by_id["darling"]["status"], "ok")
            self.assertTrue(report["ready"])


    def test_old_toolchain_is_not_ready(self):
        """负对照：件都在、但是 17B54 的版本串 → 判缺、拦住，不出无着色器包"""
        negctl(self)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "metal/bin").mkdir(parents=True)
            (root / "metal/bin/metal").write_bytes(b"\0metalfe-32023.830.2\0")
            (root / "metal/bin/air-lld").write_bytes(b"\0metalfe-32023.830.2\0")
            with mock.patch.dict(os.environ, {"S2A_METAL_TOOLCHAIN": str(root / "metal")}, clear=False):
                report = linuxenv.check({"targetDir": str(root), "shell": str(root / "Shell")})
            by_id = {item["id"]: item for item in report["checks"]}
            self.assertEqual(by_id["metal"]["status"], "missing")
            self.assertIn("metalfe-32023.830.2", by_id["metal"]["message"])
            self.assertFalse(report["ready"])


if __name__ == "__main__":
    unittest.main()
