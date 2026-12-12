#!/usr/bin/env python3
"""adoptMac（pack/jobs/ipa.py adopt_mac_product）：别处（x86_64 Linux / Windows 一键出包 --target mac）出好的 macOS 产物根收进游戏库 image/mac。
期望手写：
① 收一份产物根 → image/mac 里有原样文件、manifest.json 按收进来的镜像量（files 覆盖 keys.tsv / main.npdm，不含 manifest.json 自身），game.json 记 imageKey / adoptedMacFrom
② 产物根是出包机组的联接（目录是软链）：收进来是实体文件 / 目录，镜像里不再有指向游戏库外的软链
③ 同一份产物再收一次：skipped，manifest.json 一个字节都不动（不重写镜像）
④ 负对照：产物根缺直连库 keys.tsv / 缺 main.npdm → 报错、不留 mac.partial、原镜像不动
⑤ 顶层 pkg/ 与 *.log 不进镜像（prune_runtime_extras：不是运行依赖）
"""
import json
import os
import shutil
import tempfile
from pathlib import Path
import unittest
from unittest import mock

import jobcase  # noqa: E402（作业上下文替身统一工厂）
import ipa
import layout


def negctl(case):
    """反证那段的输出包进负对照标记（tools/test_wired_lint.py：门禁红步摘要据此剔除按设计红出的行）"""
    print('【负对照开始】', flush=True)
    case.addCleanup(print, '【负对照结束】', flush=True)

GID = "010001B005E5C000"


class AdoptMac(unittest.TestCase):

    def setUp(self):
        t = tempfile.TemporaryDirectory(prefix="s2arm adoptmac ")
        self.addCleanup(t.cleanup)
        self.root = Path(t.name)
        self.c = jobcase.fake_context(self.root, library=self.root / "library", work_root=self.root / "work", engine=self.root, env=lambda: {})
        self.c.library.mkdir()
        (self.root / "pack").symlink_to(Path(ipa.__file__).resolve().parents[1], target_is_directory=True)   # 替身引擎根也带 pack（current_shell_id 读 pack/shell 清单）
        self.c.r = dict(gameId=GID.lower())
        self.game = dict(id=GID, name="测试款")
        self.c.game = lambda: self.game   # 作业上下文替身（SimpleNamespace）没有 game()：起局 / 收产物只读 id 与 name

    def product(self, *, keys=True, npdm=True, linked=False):
        r = self.root / "product"
        if r.exists():
            shutil.rmtree(r)
        r.mkdir()
        if npdm:
            (r / "main.npdm").write_bytes(b"npdm")
        (r / "main").write_bytes(b"code")
        (r / "romfs").mkdir(exist_ok=True); (r / "romfs/main.data").write_bytes(b"R" * 32)
        (r / "ctl").mkdir(exist_ok=True); (r / "ctl/control.nacp").write_bytes(b"nacp")
        (r / "shaders/direct").mkdir(parents=True, exist_ok=True)
        if keys:
            (r / "shaders/direct/keys.tsv").write_text("k\t1\n")
            (r / "shaders/direct/pipelines").mkdir(exist_ok=True)
            (r / "shaders/direct/pipelines/p0001.mtl4archive").write_bytes(b"arch")
        if linked:   # 出包机组工作根：romfs 是软链（product() 用 junction），其余是实文件
            store = self.root / "store" / "romfs"; store.mkdir(parents=True, exist_ok=True)
            (store / "data.bin").write_bytes(b"D" * 64)
            shutil.rmtree(r / "romfs"); (r / "romfs").symlink_to(store, target_is_directory=True)
        (r / "build.log").write_text("log")
        (r / "pkg").mkdir(exist_ok=True); (r / "pkg/junk.bin").write_bytes(b"j")
        return r

    def adopt(self, root):
        self.c.r = dict(gameId=GID.lower(), productRoot=str(root))
        return ipa.adopt_mac_product(self.c)

    def image(self):
        return layout.image_mac(self.c, GID)

    def test_lands_with_manifest_and_marks(self):
        r = self.adopt(self.product())
        image = self.image()
        self.assertEqual(r["imageKey"], layout.game_info(self.c, GID)["imageKey"])
        self.assertEqual((image / "shaders/direct/keys.tsv").read_text(), "k\t1\n")
        manifest = json.loads((image / "manifest.json").read_text())
        self.assertEqual(manifest["gameId"], GID)
        self.assertEqual(manifest["memoryRequirementsVersion"], 2)
        self.assertIn("shaders/direct/keys.tsv", manifest["files"])   # ①
        self.assertIn("main.npdm", manifest["files"])
        self.assertNotIn("manifest.json", manifest["files"])           # 清单不含自己
        self.assertEqual(Path(r["image"]).resolve(), image.resolve())   # macOS 上 /tmp 解析成 /private/tmp：比路径本身

    def test_linked_product_becomes_real_files(self):
        self.adopt(self.product(linked=True))
        self.assertFalse((self.image() / "romfs").is_symlink())        # ②
        self.assertEqual((self.image() / "romfs/data.bin").read_bytes(), b"D" * 64)

    def test_same_product_twice_is_skipped(self):
        root = self.product()
        first = self.adopt(root)
        stamp = (self.image() / "manifest.json").stat().st_mtime_ns
        second = self.adopt(root)
        self.assertTrue(second.get("skipped"))                         # ③
        self.assertEqual(second["image"], first["image"])
        self.assertEqual((self.image() / "manifest.json").stat().st_mtime_ns, stamp)

    def test_missing_direct_library_is_refused_and_old_image_kept(self):
        negctl(self)
        self.adopt(self.product())                                     # 先有一份好的镜像
        good = (self.image() / "shaders/direct/keys.tsv").read_text()
        with self.assertRaises(Exception) as caught:
            self.adopt(self.product(keys=False))                       # ④ 负对照
        self.assertEqual(getattr(caught.exception, "code", ""), "package_failed")
        self.assertEqual((self.image() / "shaders/direct/keys.tsv").read_text(), good)
        self.assertFalse(self.image().with_name("mac.partial").exists())

    def test_missing_program_description_is_refused(self):
        negctl(self)
        with self.assertRaises(Exception) as caught:
            self.adopt(self.product(npdm=False))                       # ④ 负对照
        self.assertEqual(getattr(caught.exception, "code", ""), "package_failed")
        self.assertFalse(self.image().exists())

    def test_pkg_and_logs_are_pruned(self):
        self.adopt(self.product())
        self.assertFalse((self.image() / "pkg").exists())              # ⑤
        self.assertFalse((self.image() / "build.log").exists())


if __name__ == "__main__":
    unittest.main()
