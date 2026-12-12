# SPDX-License-Identifier: Apache-2.0
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
import unittest.mock

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "pack"))
from metal import toolchain


def negctl(case):
    """反证那段的输出包进负对照标记（tools/test_wired_lint.py：门禁红步摘要据此剔除按设计红出的行）"""
    print('【负对照开始】', flush=True)
    case.addCleanup(print, '【负对照结束】', flush=True)

# 版本串期望手写：钉死资产 27A266a 解出的 bin/metal、air-lld、air-nt、air-pack 实测同为 NEW；旧资产 17B54 为 OLD
NEW = b"metalfe-32023.921.6"
OLD = b"metalfe-32023.830.2"


def _binary(stamp: bytes) -> bytes:
    """假 Mach-O：只带编译器版本串（真件里这串夹在 "Apple metal version 32023.x (" 与 ")" 之间）"""
    return b"\xcf\xfa\xed\xfe\0Apple metal version 32023 (" + stamp + b")\0"


def _layout(root: Path, frontend: bytes, translator: bytes = NEW) -> None:
    for rel, stamp in (("bin/metal", frontend), ("bin/air-lld", frontend), ("bin/air-nt", translator), ("bin/air-pack", translator)):
        (root / rel).parent.mkdir(parents=True, exist_ok=True)
        (root / rel).write_bytes(_binary(stamp))
    (root / "bin/air-tt").write_bytes(b"tt")
    (root / "lib").mkdir(parents=True, exist_ok=True)
    (root / "lib/libapplegpu-nt.dylib").write_bytes(b"gpu")


class ToolchainLayout(unittest.TestCase):
    def test_normalizes_an_existing_toolchain(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / "Metal.xctoolchain/usr/metal/32023"
            (source / "bin").mkdir(parents=True)
            (source / "lib/clang/32023/include").mkdir(parents=True)
            (source / "lib/clang/32023/lib/darwin").mkdir(parents=True)
            (source / "bin/metal").write_bytes(_binary(NEW))
            (source / "bin/air-lld").write_bytes(_binary(NEW))
            (source / "lib/clang/32023/include/metal_stdlib").write_text("", encoding="utf-8")
            (source / "lib/clang/32023/lib/darwin/libmetal_rt_osx.a").write_bytes(b"rt")
            (source / "lib/clang/32023/lib/darwin/libmetal_rt_ios.a").write_bytes(b"rt-ios")
            destination = Path(temporary) / "out"
            root = toolchain.install_from_directory(Path(temporary) / "Metal.xctoolchain", destination)
            self.assertTrue((root / "bin/metal").is_file())
            self.assertTrue((root / "bin/metallib").is_symlink())
            self.assertTrue((root / "lib/clang/32023/include/metal_stdlib").is_file())
            # iOS 目标要 libmetal_rt_ios.a：_extract_minimal 必须整份 clang 资源，不能只挑 osx
            self.assertTrue((root / "lib/clang/32023/lib/darwin/libmetal_rt_ios.a").is_file())

    def test_keeps_the_pipeline_translator_and_only_apple_backends(self):
        """随包管线要 metal-tt 与苹果 GPU 后端（同一资产里）；AMD / Intel 后端不收。期望手写：按 TRANSLATOR_FILES 的清单"""
        negctl(self)
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / "Metal.xctoolchain/usr/metal/32023"
            for rel in ("bin/metal", "bin/air-lld", "bin/air-tt", "bin/air-nt", "bin/air-pack",
                        "lib/air-nt/config.yaml", "lib/applegpu25-nt/runtime.gen15.metallib",
                        "lib/libapplegpu-nt.dylib", "lib/libapplegpu24-nt.dylib", "lib/wrapper-nt.dylib", "lib/libMTLPasses.dylib",
                        "lib/libAMDNTPlugin.dylib", "lib/amd_13/libAMDNTPlugin.dylib", "lib/libigc.dylib"):
                (source / rel).parent.mkdir(parents=True, exist_ok=True)
                (source / rel).write_bytes(rel.encode() + _binary(NEW))
            (source / "bin/amdgpu-nt").symlink_to("air-nt")
            root = toolchain.install_from_directory(Path(temporary) / "Metal.xctoolchain", Path(temporary) / "out")
            for rel in ("bin/air-tt", "bin/air-nt", "bin/air-pack", "lib/air-nt/config.yaml", "lib/applegpu25-nt/runtime.gen15.metallib",
                        "lib/libapplegpu-nt.dylib", "lib/libapplegpu24-nt.dylib", "lib/wrapper-nt.dylib", "lib/libMTLPasses.dylib"):
                self.assertEqual((root / rel).read_bytes(), rel.encode() + _binary(NEW), rel)
            for name, target in (("metal-tt", "air-tt"), ("applegpu-nt", "air-nt"), ("metal-nt", "air-nt"), ("metal-pack", "air-pack"), ("metallib", "air-lld")):
                self.assertEqual(os.readlink(root / "bin" / name), target, name)
            for rel in ("lib/libAMDNTPlugin.dylib", "lib/amd_13", "lib/libigc.dylib", "bin/amdgpu-nt"):
                self.assertFalse((root / rel).exists() or (root / rel).is_symlink(), rel)
            self.assertTrue(toolchain.translator_available(root))
            (root / "lib/libapplegpu-nt.dylib").unlink(); (root / "lib/libapplegpu24-nt.dylib").unlink()
            self.assertFalse(toolchain.translator_available(root))   # 负对照：没有任何苹果后端就不算能出随包管线

    def test_install_has_no_licence_gate(self):
        """不弹许可、不拦截：install() 直接往下走，第一道停在真缺的解密工具 ipsw 上（期望手写：PATH 与 S2A_IPSW 都没有 ipsw）"""
        with tempfile.TemporaryDirectory() as temporary:
            env = {k: v for k, v in os.environ.items() if k != "S2A_IPSW"}
            env["PATH"] = temporary
            with unittest.mock.patch.dict(os.environ, env, clear=True):
                with self.assertRaises(toolchain.ToolchainError) as caught:
                    toolchain.install(Path(temporary) / "out")
            self.assertIn("ipsw", str(caught.exception))


class VersionPin(unittest.TestCase):
    """认件只认二进制里的 metalfe- 串，不认 version.txt（安装时照常量写，手拼混装目录也写成钉死版本）"""

    def test_pin_is_the_27_asset(self):
        self.assertEqual((toolchain.VERSION, toolchain.FRONTEND), ("27A266a", NEW.decode()))

    def test_whole_27_layout_passes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            _layout(root, NEW)
            self.assertEqual(toolchain.mismatches(root, translator=True), [])
            self.assertTrue(toolchain.available(root))
            self.assertTrue(toolchain.translator_available(root))

    def test_old_frontend_under_a_27_version_txt_is_rejected(self):
        """负对照：17B54 的件 + 写着 27A266a 的 version.txt（_install 旧行为造出的样子）"""
        negctl(self)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            _layout(root, OLD, OLD)
            (root / "version.txt").write_text("MetalToolchain 27A266a\n", encoding="utf-8")
            self.assertFalse(toolchain.available(root))
            self.assertEqual(toolchain.mismatches(root), ["bin/metal=metalfe-32023.830.2", "bin/air-lld=metalfe-32023.830.2"])

    def test_mixed_layout_is_rejected(self):
        """负对照：前端 17B54、翻译器 27（12-08 手拼目录的样子）——随包管线不能出"""
        negctl(self)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            _layout(root, OLD, NEW)
            self.assertFalse(toolchain.translator_available(root))
            self.assertEqual(toolchain.mismatches(root, translator=True),
                             ["bin/metal=metalfe-32023.830.2", "bin/air-lld=metalfe-32023.830.2"])

    def test_install_refuses_an_old_source_and_writes_nothing(self):
        """负对照：源是 17B54 → 拒装，目标目录一个文件都不建"""
        negctl(self)
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / "Metal.xctoolchain/usr/metal/32023"
            _layout(source, OLD, OLD)
            destination = Path(temporary) / "out"
            with self.assertRaises(toolchain.ToolchainError) as caught:
                toolchain.install_from_directory(Path(temporary) / "Metal.xctoolchain", destination)
            self.assertIn("metalfe-32023.830.2", str(caught.exception))
            self.assertFalse(destination.exists())


def _jwt(payload: dict) -> str:
    """照 Pallas 回包形状拼一个 JWT：头.载荷.签名（签名不校验，取钥只读载荷）"""
    import base64, json
    enc = lambda d: base64.urlsafe_b64encode(json.dumps(d).encode()).decode().rstrip("=")
    return enc({"alg": "ES256"}) + "." + enc(payload) + ".c2ln"


class CatalogKey(unittest.TestCase):
    """目录条目样本取自 gdmf.apple.com/v2/assets 真实回包的字段结构；钥值是假值"""
    FAKE_KEY = "ZmFrZS1rZXktZm9yLXVuaXQtdGVzdHMtb25seS0xMjM="
    NAME = "E0AAC6EC-858D-41B2-91C3-3E653FC184CD.aar"
    # 12e44e80… 的 base64，即 toolchain.SHA256 手算转码
    SHA_B64 = "EuROgEfKis5q8/920oAOTEWy4kXxXCT+60dXQA7p7wk="

    def entry(self, build="27A266a", name=NAME, key=FAKE_KEY, sha=SHA_B64):
        return {"Build": build, "AssetType": "com.apple.MobileAsset.MetalToolchain",
                "__RelativePath": f"com_apple_MobileAsset_MetalToolchain/{name}",
                "_Measurement-SHA256": sha, "ArchiveDecryptionKey": key,
                "__BaseURL": "https://updates.cdn-apple.com/2025/mobileassets/022-20354/x/"}

    def test_picks_the_pinned_entry(self):
        other = self.entry(build="17B54", name="637B0E26-E00A-488B-BA3B-CB50A8ECFD74.aar",
                           key="b3RoZXI=", sha="AAAA")
        reply = _jwt({"Assets": [other, self.entry()], "AssetAudience": "x"})
        self.assertEqual(toolchain.key_from_catalog(reply), self.FAKE_KEY)

    def test_rejects_entry_whose_sha_differs(self):
        reply = _jwt({"Assets": [self.entry(sha="AAAA")]})
        with self.assertRaises(toolchain.ToolchainError) as caught:
            toolchain.key_from_catalog(reply)
        self.assertIn("SHA-256", str(caught.exception))

    def test_reports_catalog_error_status(self):
        reply = _jwt({"Status": "404 Not Found", "Message": "Nominated asset not found"})
        with self.assertRaises(toolchain.ToolchainError) as caught:
            toolchain.key_from_catalog(reply)
        self.assertIn("404 Not Found", str(caught.exception))

    def test_pinned_apple_root_is_the_published_one(self):
        """目录站点 TLS 链挂在 Apple Root CA 下，Linux 的公共证书包里没有它；内嵌那张的指纹须等于公开指纹
        （期望值取自 macOS 系统根证书库与 gdmf.apple.com 实际下发的根，两处一致）"""
        import hashlib, ssl
        der = ssl.PEM_cert_to_DER_cert(toolchain.APPLE_ROOT_CA)
        self.assertEqual(hashlib.sha256(der).hexdigest(),
                         "b0b1730ecbc7ff4505142c49f1295e6eda6bcaed7e2c68c5be91b5a11001f024")


if __name__ == "__main__":
    unittest.main()
