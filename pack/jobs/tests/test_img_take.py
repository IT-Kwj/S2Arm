# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""桌面安卓出包写 IMG 时接走共用解包里的 RomFS（12-16，pack/img.py take_romfs + copy_std keep_link + pack/jobs/build.py _park_taken）：
  ① 接走前提成立：产物根各版本里与解包那份同字节的 romfs.std（克隆）换成指向解包那份的软链 + 身份记录，别的内容的版本不动；解包那份不动
  ② 解包那份有第二个硬链接 / 本版本内容不同 → 不接（None），产物根一个都不换
  ③ copy_std keep_link：解包那份搬进 IMG 段后删掉，产物根软链留着（悬空，等拷回）
  ④ write 带 take：资源包里的 RomFS 行写 IMG 前先删、rom 换成本版本的软链、build 收 take=True、写完在解包目录留 TAKEN（段偏移 / 段长 / 原修改时间）
  ⑤ 交付后 park_romfs：TAKEN → 指针，拷回逐字节同原件、修改时间同原件，产物根 share_std check 照过
  ⑥ TAKEN 与 IMG 头段长对不上 → 不记指针、TAKEN 删掉，解包快照判不能复用（下次重新解包）
  ⑦ 没有 os.pread 的 Python（Windows）：①⑤ 照样走通（12-21 Windows 桌面出安卓包 _same_std 用 os.pread，「打包 .s2arm」AttributeError 整单失败）
期望值都按造的字节手算，不跑被测实现推导"""
import importlib.util
import json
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


def load(name, rel):
    spec = importlib.util.spec_from_file_location(name, ROOT / rel)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


img = load("s2a_test_img_take", "pack/img.py")
share_std = load("s2a_test_share_std_take", "pack/share_std.py")

PAGE = 16384
GID = "0100F43008C44000"
MTIME = 1_700_000_000_123_456_789


def make_img(path, romfs_len, romfs=b""):
    """最小真 IMG（pack/img.py v1 头）：RomFS 段在 PAGE，段长 romfs_len，目录表空"""
    import struct
    hdr = struct.Struct('<8sII16s64s5Q')
    total = PAGE + romfs_len
    with open(path, "wb") as f:
        f.write(hdr.pack(b"S2AIMG01", 1, 0, GID.encode(), b"", PAGE, romfs_len, total, 0, total).ljust(PAGE, b"\0"))
        f.write(romfs)


class Take(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="s2a-take-"))
        self.base = self.tmp / "build"
        self.ext = self.base / "extract"
        (self.ext / "exefs").mkdir(parents=True)
        (self.ext / "exefs/main").write_bytes(b"M" * 100)
        self.romfs = bytes((i * 7 + 3) % 251 for i in range(300_000))   # 跨三块样本（64 KB）、非周期
        self.std = self.ext / "romfs.std"
        self.std.write_bytes(self.romfs)
        os.utime(self.std, ns=(1_700_000_000_000_000_000, MTIME))
        build.atomic(self.base / "extract-checkpoint.json", {"inputIdentity": "ID", "files": {"exefs/main": [100, ""], "romfs.std": [300_000, ""]}})
        self.roots = self.tmp / "roots"
        self.cur, self.old, self.other = self.roots / "kuan@v2", self.roots / "kuan@v1", self.roots / "kuan@x"
        for d in (self.cur, self.old, self.other):
            d.mkdir(parents=True)
        (self.cur / "romfs.std").write_bytes(self.romfs)   # 克隆在单测里用整拷代替：判据看普通文件 + 同字节
        (self.old / "romfs.std").write_bytes(self.romfs)
        diff = bytearray(self.romfs); diff[150_000] ^= 0xFF   # 同长、中间一块不同
        (self.other / "romfs.std").write_bytes(bytes(diff))
        self.c = SimpleNamespace(engine=ROOT, emit=lambda *a, **k: None, check=lambda: None)
        import library
        self.patches = [patch.object(library, "_kept_mark", return_value=self.base / "extract.kept"), patch.object(build, "shared_dir", return_value=self.base),
                        patch.object(build, "input_identity", return_value="ID"), patch.object(build, "folder_stamp", return_value=None)]
        for p in self.patches:
            p.start()

    def tearDown(self):
        for p in self.patches:
            p.stop()
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def real_std(self):
        return os.path.realpath(self.std)

    def test_take_swaps_clones_to_links(self):
        got = img.take_romfs(str(self.cur), str(self.ext))
        self.assertEqual(got, (str(self.cur / "romfs.std"), {"length": 300_000, "mtimeNs": MTIME}))
        for v in (self.cur, self.old):
            self.assertTrue((v / "romfs.std").is_symlink())
            self.assertEqual(os.readlink(v / "romfs.std"), self.real_std())
            self.assertEqual(json.loads((v / ".romfs.std.src").read_text()), {"path": self.real_std(), "size": 300_000, "mtime_ns": MTIME})
            self.assertIsNone(share_std.check(str(v)))
        self.assertFalse((self.other / "romfs.std").is_symlink())   # 内容不同的版本不动
        self.assertEqual(self.std.read_bytes(), self.romfs)           # 解包那份不动

    def test_no_take_when_hardlinked_or_current_differs(self):
        os.link(self.std, self.tmp / "second-name")
        self.assertIsNone(img.take_romfs(str(self.cur), str(self.ext)))
        (self.tmp / "second-name").unlink()
        self.assertIsNone(img.take_romfs(str(self.other), str(self.ext)))
        for v in (self.cur, self.old, self.other):
            self.assertFalse((v / "romfs.std").is_symlink())

    def test_copy_std_keep_link_moves_extract_and_keeps_link(self):
        rom, _ = img.take_romfs(str(self.cur), str(self.ext))
        part = self.tmp / "game.img.part"
        part.write_bytes(b"\0" * PAGE)
        self.assertEqual(img.copy_std(rom, str(part), PAGE, lambda n: None, True, keep_link=True), 300_000)
        self.assertEqual(part.read_bytes()[PAGE:], self.romfs)
        self.assertFalse(self.std.exists())
        self.assertTrue(os.path.islink(rom))

    def test_write_with_take_leaves_note(self):
        out = self.tmp / "out/game.img"
        out.parent.mkdir()
        pack = self.tmp / "pack"
        pack.mkdir()
        (pack / "romfs.std").write_bytes(self.romfs)   # make_pack 拷进资源包的那份（Mac 上是解包的克隆）
        (pack / "index.tsv").write_text("romfs.std\t300000\tH\n", encoding="utf-8")
        seen = {}

        def fake_build(rom, others, out_path, gid, pack_id, romfs_index, say=print, consume=False, free_real=None, take=False):
            seen.update(rom=rom, take=take, consume=consume, pack_std=(pack / "romfs.std").exists())
            make_img(out_path, 300_000)
            return out_path
        with patch.object(img, "build", side_effect=fake_build), patch.object(img, "default_romfs_index", return_value="x"):
            img.write(str(self.cur), str(pack), str(out), gid=GID, take=str(self.ext))
        # 写 IMG 之前资源包里那份已删：克隆共享块，不删它截短解包那份腾不出空间（实测写 IMG 时 df 仍掉 23 GB）
        self.assertEqual(seen, {"rom": str(self.cur / "romfs.std"), "take": True, "consume": False, "pack_std": False})
        self.assertEqual(json.loads((self.ext / img.TAKEN).read_text()), {"offset": PAGE, "length": 300_000, "mtimeNs": MTIME})

    def test_park_taken_then_restore_round_trip(self):
        rom, _ = img.take_romfs(str(self.cur), str(self.ext))
        g = self.tmp / "game.img"
        part = self.tmp / "g.part"
        part.write_bytes(b"\0" * PAGE)
        img.copy_std(rom, str(part), PAGE, lambda n: None, True, keep_link=True)
        make_img(g, 300_000, part.read_bytes()[PAGE:])
        build.atomic(self.ext / img.TAKEN, {"offset": PAGE, "length": 300_000, "mtimeNs": MTIME})
        self.assertEqual(build.park_romfs(self.c, {"id": GID}, g), 300_000)
        self.assertFalse((self.ext / img.TAKEN).exists())
        p = build.parked_romfs(self.c, self.ext)
        self.assertEqual((p["offset"], p["length"], p["mtimeNs"]), (PAGE, 300_000, MTIME))
        self.assertFalse(build.extract_valid(self.c, {}))
        self.assertTrue(build.extract_valid(self.c, {}, parked=True))
        self.assertEqual(build.restore_romfs(self.c, self.ext, p), 300_000)
        self.assertEqual(self.std.read_bytes(), self.romfs)
        self.assertEqual(self.std.stat().st_mtime_ns, MTIME)
        for v in (self.cur, self.old):
            self.assertIsNone(share_std.check(str(v)))
            self.assertEqual((v / "romfs.std").read_bytes(), self.romfs)

    def test_without_pread_like_windows(self):
        saved = getattr(os, "pread", None)
        if saved is not None:
            del os.pread
        try:
            self.test_take_swaps_clones_to_links()          # take_romfs → _same_std
            for v in (self.cur, self.old):                 # 回到接走前：产物根各版本换回同字节的普通文件
                os.unlink(v / "romfs.std"); os.unlink(v / ".romfs.std.src")
                (v / "romfs.std").write_bytes(self.romfs)
            self.test_park_taken_then_restore_round_trip()  # park_romfs 走 TAKEN；restore_romfs 拷回
            a, b = self.tmp / "a.bin", self.tmp / "b.bin"   # _same_bytes（park_romfs 无 TAKEN 时比 IMG 段与解包那份）：a 的 [7, 7+300000) 对 b 的 [0, 300000)
            a.write_bytes(b"x" * 7 + self.romfs); b.write_bytes(self.romfs)
            self.assertTrue(build._same_bytes(a, 7, b, 0, 300_000))
            b.write_bytes(self.romfs[:-1] + bytes([self.romfs[-1] ^ 1]))   # 尾块最后一字节不同
            self.assertFalse(build._same_bytes(a, 7, b, 0, 300_000))
        finally:
            if saved is not None:
                os.pread = saved

    def test_taken_mismatch_leaves_no_pointer(self):
        g = self.tmp / "game.img"
        make_img(g, 299_999)   # 段长与接走记录差 1 字节
        self.std.unlink()
        build.atomic(self.ext / img.TAKEN, {"offset": PAGE, "length": 300_000, "mtimeNs": MTIME})
        self.assertEqual(build.park_romfs(self.c, {"id": GID}, g), 0)
        self.assertFalse((self.ext / build.PARKED).exists())
        self.assertFalse((self.ext / img.TAKEN).exists())
        self.assertFalse(build.extract_valid(self.c, {}, parked=True))   # 下次出包重新解包


if __name__ == "__main__":
    unittest.main()
