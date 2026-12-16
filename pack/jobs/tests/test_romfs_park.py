# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""出包写完 IMG 不留解包那份 RomFS（12-16，build.park_romfs / restore_romfs）：
  ① IMG 的 RomFS 段与解包 romfs.std 同一份 → 删 romfs.std、记指针；缺省校验（物理事实）判不在，parked=True 判能复用；
     产物根克隆换成软链 + 身份记录；拷回后逐字节同原件、修改时间同原件，产物根 share_std check 照过
  ② 段与 romfs.std 不是同一份（中间一块不同）→ 不腾，原件原样在
  ③ IMG 被换（修改时间变）/ 被删 → 指针作废，parked=True 也判不能复用，parked_why 给真原因（ensure_extract 黄字说明再重解原件，不拷错东西）
  ④ 拷回中途失败（IMG 被截短）→ 报 disk_io_error 带原句，不留半截 romfs.std、指针还在（不悄悄退回重解）
  ⑤ 拷回打一行「RomFS 从 IMG 拷回 N GB / 秒数」
期望值都按造的字节手算，不跑被测实现推导"""
import os
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

JOBS = Path(__file__).resolve().parents[1]
ROOT = JOBS.parents[1]
sys.path.insert(0, str(JOBS))
sys.path.insert(0, str(ROOT))
import build      # noqa: E402
import importlib.util  # noqa: E402
_spec = importlib.util.spec_from_file_location("s2a_test_share_std", ROOT / "pack/share_std.py")
share_std = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(share_std)

PAGE = 16384
GID = "0100F43008C44000"


def make_img(path, romfs):
    """最小真 IMG（pack/img.py v1 头）：RomFS 段在 PAGE，目录表空"""
    import struct
    hdr = struct.Struct('<8sII16s64s5Q')
    total = PAGE + len(romfs)
    with open(path, "wb") as f:
        f.write(hdr.pack(b"S2AIMG01", 1, 0, GID.encode(), b"", PAGE, len(romfs), total, 0, total).ljust(PAGE, b"\0"))
        f.write(romfs)


class RomfsPark(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="s2a-park-"))
        self.base = self.tmp / "build"
        self.ext = self.base / "extract"
        (self.ext / "exefs").mkdir(parents=True)
        (self.ext / "exefs/main").write_bytes(b"M" * 100)
        self.romfs = bytes((i * 7 + 3) % 251 for i in range(300_000))   # 跨三块样本（64 KB）的非周期内容
        (self.ext / "romfs.std").write_bytes(self.romfs)
        os.utime(self.ext / "romfs.std", ns=(1_700_000_000_000_000_000, 1_700_000_000_123_456_789))
        files = {"exefs/main": [100, ""], "romfs.std": [len(self.romfs), ""]}
        build.atomic(self.base / "extract-checkpoint.json", {"inputIdentity": "ID", "files": files})
        self.version = self.tmp / "roots/kuan@v1"
        self.version.mkdir(parents=True)
        (self.version / "romfs.std").write_bytes(self.romfs)   # 克隆在单测里用整拷代替：判据只看是普通文件、大小同
        self.img = self.tmp / "game.img"
        self.c = SimpleNamespace(engine=ROOT, emit=lambda *a, **k: None, check=lambda: None)
        import library
        self.patches = [patch.object(library, "_kept_mark", return_value=self.base / "extract.kept"), patch.object(build, "shared_dir", return_value=self.base), patch.object(build, "input_identity", return_value="ID"),
                        patch.object(build, "folder_stamp", return_value=None)]
        for p in self.patches:
            p.start()

    def tearDown(self):
        for p in self.patches:
            p.stop()
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_park_then_restore_round_trip(self):
        make_img(self.img, self.romfs)
        self.assertEqual(build.park_romfs(self.c, {"id": GID}, self.img), 300_000)
        self.assertFalse((self.ext / "romfs.std").exists())
        self.assertTrue((self.base / "extract.kept").is_file())   # 空闲清扫不当残留删
        self.assertFalse(build.extract_valid(self.c, {}))
        self.assertTrue(build.extract_valid(self.c, {}, parked=True))
        self.assertTrue(build.park_root_std(self.c, self.version, self.ext))
        self.assertTrue((self.version / "romfs.std").is_symlink())
        p = build.parked_romfs(self.c, self.ext)
        self.assertEqual((p["offset"], p["length"]), (PAGE, 300_000))
        self.assertEqual(build.restore_romfs(self.c, self.ext, p), 300_000)
        self.assertEqual((self.ext / "romfs.std").read_bytes(), self.romfs)
        self.assertEqual((self.ext / "romfs.std").stat().st_mtime_ns, 1_700_000_000_123_456_789)
        self.assertFalse((self.ext / build.PARKED).exists())
        self.assertTrue(build.extract_valid(self.c, {}))
        self.assertIsNone(share_std.check(str(self.version)))
        self.assertEqual((self.version / "romfs.std").read_bytes(), self.romfs)

    def test_android_adapter_parks_extract_and_roots(self):
        # 安卓桌面出包交付后（pack/targets/android/adapter.py park）：解包那份删掉、产物根各版本克隆换成软链
        from pack.targets.android import adapter
        make_img(self.img, self.romfs)
        self.c.redact = str
        adapter.park(self.c, {"id": GID}, self.img, self.tmp / "roots", self.ext)
        self.assertFalse((self.ext / "romfs.std").exists())
        self.assertTrue((self.version / "romfs.std").is_symlink())
        self.assertEqual(os.readlink(self.version / "romfs.std"), os.path.realpath(self.ext) + os.sep + "romfs.std")
        import inspect
        src = inspect.getsource(adapter.build)
        self.assertLess(src.index("deliver(c, gid, game, out, program, pack)"), src.index("park(c, game, img, out / 'roots', extraction)"))   # 交付之后才腾

    def test_restore_failure_reports_real_cause(self):
        make_img(self.img, self.romfs)
        build.park_romfs(self.c, {"id": GID}, self.img)
        p = build.parked_romfs(self.c, self.ext)
        with open(self.img, "r+b") as f:
            f.truncate(PAGE + 200_000)   # 拷到 200000 字节处提前读完
        from core import Failure
        with self.assertRaises(Failure) as e:
            build.restore_romfs(self.c, self.ext, p)
        self.assertEqual(e.exception.code, "disk_io_error")
        self.assertIn("比记录的短 100000 字节", str(e.exception))
        self.assertFalse((self.ext / "romfs.std").exists())
        self.assertFalse((self.ext / "romfs.std.part").exists())
        self.assertTrue((self.ext / build.PARKED).is_file())

    def test_restore_prints_size_and_seconds(self):
        import contextlib, io, re
        make_img(self.img, self.romfs)
        build.park_romfs(self.c, {"id": GID}, self.img)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            build.restore_romfs(self.c, self.ext, build.parked_romfs(self.c, self.ext))
        self.assertRegex(err.getvalue(), r"RomFS 从 IMG 拷回 0\.00 GB / \d+\.\d 秒")

    def test_deleted_img_gives_reason(self):
        make_img(self.img, self.romfs)
        build.park_romfs(self.c, {"id": GID}, self.img)
        self.img.unlink()
        self.assertIn("不在了", build.parked_why(self.c, self.ext))
        self.assertFalse(build.extract_valid(self.c, {}, parked=True))
        src = open(build.__file__, encoding="utf-8").read()
        at = src.index("def ensure_extract(")
        self.assertLess(src.index("parked_why(c, extraction)", at), src.index("_rmtree(extraction)", at))   # 删解包重解之前先说原因

    def test_different_segment_is_not_parked(self):
        bad = bytearray(self.romfs)
        bad[150_000] ^= 0xFF   # 中间那块样本里
        make_img(self.img, bytes(bad))
        self.assertEqual(build.park_romfs(self.c, {"id": GID}, self.img), 0)
        self.assertEqual((self.ext / "romfs.std").read_bytes(), self.romfs)
        self.assertFalse((self.ext / build.PARKED).exists())

    def test_replaced_img_voids_pointer(self):
        make_img(self.img, self.romfs)
        build.park_romfs(self.c, {"id": GID}, self.img)
        st = self.img.stat()
        os.utime(self.img, ns=(st.st_atime_ns, st.st_mtime_ns + 1_000_000_000))
        self.assertIsNone(build.parked_romfs(self.c, self.ext))
        self.assertIn("被换过", build.parked_why(self.c, self.ext))
        self.assertFalse(build.extract_valid(self.c, {}, parked=True))


if __name__ == "__main__":
    unittest.main()
