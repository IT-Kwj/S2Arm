#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Linux 出包入口认 Metal 工具链（pack/orch/oneclick_win.py _linux_metal_ready）。期望手写：
① 件齐、四件都是钉死资产 27A266a 的版本串 metalfe-32023.921.6 → True，S2A_METAL_TOOLCHAIN 写回这份目录（子进程与 xcrun 垫片只用它）
② 负对照：前端是 17B54 的 metalfe-32023.830.2、翻译器是 27（手拼混装）→ 抛 Fail，消息写出哪件什么版本；不当「没装」静默出无着色器包
③ 工具链目录不存在 → False（没装照旧黄字跳过）
"""
import os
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

NEW = b"metalfe-32023.921.6"
OLD = b"metalfe-32023.830.2"


def _host(root: Path, frontend: bytes) -> dict:
    tc = root / "tc"
    for rel, stamp in (("bin/metal", frontend), ("bin/air-lld", frontend), ("bin/air-nt", NEW), ("bin/air-pack", NEW)):
        (tc / rel).parent.mkdir(parents=True, exist_ok=True)
        (tc / rel).write_bytes(b"\0" + stamp + b"\0")
    (root / "shim").mkdir()
    (root / "shim/xcrun").write_text("", encoding="utf-8")
    (root / "darling/bin").mkdir(parents=True)
    (root / "darling/bin/darling-run").write_text("", encoding="utf-8")
    (root / "darling/libexec/darling").mkdir(parents=True)
    return {"S2A_METAL_BACKEND": "darling", "S2A_METAL_TOOLCHAIN": str(tc),
            "S2A_METAL_SHIM": str(root / "shim"), "S2A_DARLING_INSTALL": str(root / "darling")}


class LinuxMetalReady(unittest.TestCase):
    def test_pinned_toolchain_is_ready_and_exported(self):
        with tempfile.TemporaryDirectory() as temporary:
            env = _host(Path(temporary), NEW)
            with mock.patch.dict(os.environ, env, clear=False):
                self.assertTrue(oneclick_win._linux_metal_ready())
                self.assertEqual(os.environ["S2A_METAL_TOOLCHAIN"], str(Path(temporary) / "tc"))

    def test_old_frontend_fails_loudly(self):
        negctl(self)   # 负对照
        with tempfile.TemporaryDirectory() as temporary:
            env = _host(Path(temporary), OLD)
            with mock.patch.dict(os.environ, env, clear=False):
                with self.assertRaises(oneclick_win.Fail) as caught:
                    oneclick_win._linux_metal_ready()
            self.assertIn("bin/metal=metalfe-32023.830.2", str(caught.exception))

    def test_missing_toolchain_is_not_ready(self):
        with tempfile.TemporaryDirectory() as temporary:
            env = _host(Path(temporary), NEW)
            env["S2A_METAL_TOOLCHAIN"] = str(Path(temporary) / "none")
            with mock.patch.dict(os.environ, env, clear=False):
                self.assertFalse(oneclick_win._linux_metal_ready())


if __name__ == "__main__":
    unittest.main()
