# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""Linux 包必须带签名工具 rcodesign（#3161：0.8.0 / 0.8.1 漏了两版）：缺件、没执行权限、缺许可都拒打；官方件 SHA-256 不符拒打"""
import os
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "pack/jobs"))
from launchers.linux import bundle_ios  # noqa: E402
import devcert  # noqa: E402


class RcodesignBundled(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.d = self.root / "Engine/Binaries/Prepare/rcodesign"
        self.d.mkdir(parents=True)

    def put(self, mode=0o755, lic=True):
        (self.d / "rcodesign").write_bytes(b"x")
        (self.d / "rcodesign").chmod(mode)
        if lic:
            (self.d / "LICENSE-apple-codesign-MPL-2.0.txt").write_text("MPL")

    def test_complete_passes(self):
        self.put()
        bundle_ios.check_rcodesign(self.root)

    def test_missing_refused(self):
        cases = {"缺工具": lambda: None, "没执行权限": lambda: self.put(0o644), "缺许可": lambda: self.put(lic=False)}
        for name, make in cases.items():
            with self.subTest(name):
                for f in self.d.iterdir():
                    f.unlink()
                make()
                with self.assertRaises(SystemExit) as e:
                    bundle_ios.check_rcodesign(self.root)
                self.assertIn("rcodesign", str(e.exception))

    def test_wrong_digest_refused(self):
        (self.root / devcert.RCODESIGN_RELEASE["linux"][0]).write_bytes(b"not the official file")
        with self.assertRaises(SystemExit) as e:
            devcert.fetch_rcodesign(self.root / "out", "linux", cache=self.root)
        self.assertIn("SHA-256", str(e.exception))
        self.assertFalse((self.root / "out").exists())


if __name__ == "__main__":
    unittest.main()
