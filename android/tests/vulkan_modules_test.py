#!/usr/bin/env python3
"""Selection policy over real symbol-reader results; NSO parsing stays shared."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "android/tools"))
sys.path.insert(0, str(ROOT / "graphics/nvn/tools"))
from vulkan_modules import replaced_modules
import nso_syms
import make_pack
import gfx_api


def rows(imports=(), exports=()):
    return [(n, False, 1) for n in imports] + [(n, True, 1) for n in exports]


class Selection(unittest.TestCase):
    def run_fixture(self, mapping):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for name in mapping:
                (root / name).touch()
            with patch.object(nso_syms, "load", side_effect=lambda p: mapping[Path(p).name]), \
                 patch.object(nso_syms, "dynsyms", side_effect=lambda data: data):
                return replaced_modules(root)

    def fixture(self):
        return {"main": rows(["vkCreateInstance", "nn_os_start"]),
                "sdk": rows(exports=["nn_os_start", "nvnBootstrapLoader"]),
                "subsdk0": rows(["vk_icdGetInstanceProcAddr"], ["vkGetInstanceProcAddr", "vkCreateInstance"]),
                "subsdk1": rows(exports=["vk_icdGetInstanceProcAddr"])}

    def test_only_loader_and_driver_excluded(self):
        self.assertEqual(self.run_fixture(self.fixture()), ["subsdk0", "subsdk1"])

    def test_nvn_and_mixed_frontends_refused(self):
        for imports in [["nvnBootstrapLoader"], ["vkCreateInstance", "nvnBootstrapLoader"], ["vkCreateInstance", "eglInitialize"]]:
            with self.subTest(imports=imports):
                fixture = self.fixture(); fixture["main"] = rows(imports)
                with self.assertRaisesRegex(ValueError, "requires (a )?Vulkan"):
                    self.run_fixture(fixture)

    def test_driver_cpu_dependency_not_silently_dropped(self):
        fixture = self.fixture()
        fixture["main"] = rows(["vkCreateInstance", "cpu_helper"])
        fixture["subsdk1"] = rows(exports=["vk_icdGetInstanceProcAddr", "cpu_helper"])
        with self.assertRaisesRegex(ValueError, "non-Vulkan imports"):
            self.run_fixture(fixture)

    def test_kept_definition_satisfies_cpu_dependency(self):
        fixture = self.fixture()
        fixture["main"] = rows(["vkCreateInstance", "cpu_helper"])
        fixture["sdk"] = rows(exports=["cpu_helper"])
        fixture["subsdk1"] = rows(exports=["vk_icdGetInstanceProcAddr", "cpu_helper"])
        self.assertEqual(self.run_fixture(fixture), ["subsdk0", "subsdk1"])

    def test_direct_imports_without_embedded_driver(self):
        self.assertEqual(self.run_fixture({"main": rows(["vkCreateInstance"]), "sdk": rows()}), [])

    def test_descriptor_is_indexed_outside_removed_code_directory(self):
        with tempfile.TemporaryDirectory() as temp:
            # The package path also runs the real address-requirements collector.
            # Use the shared synthetic NSO/NPDM, not empty stand-ins.
            root = Path(make_pack.synthetic_root(temp)); staging = Path(temp) / 'work/modules'
            def rewrite(exefs, out):
                Path(out).mkdir(parents=True)
                for module in ['main', 'sdk', 'subsdk0', 'subsdk1']:
                    (Path(out) / (module + '.patched.bin')).write_bytes(b'fixture')
            with patch.object(make_pack, 'rewrite', side_effect=rewrite), \
                 patch.object(make_pack, 'stage_system_data', return_value=None), \
                 patch('vulkan_modules.replaced_modules', return_value=['subsdk0', 'subsdk1']):
                entries = dict(make_pack.entries_from_root(str(root), str(staging), direct_vulkan=True))
            self.assertIn('modules', entries)
            self.assertIn('direct-vulkan.txt', entries)
            self.assertTrue(Path(entries['exefs/addr_need.tsv']).is_file())
            self.assertEqual(Path(entries['direct-vulkan.txt']).read_text(),
                             'S2ARM_VULKAN_DIRECT_V1\nsubsdk0\nsubsdk1\n')
            self.assertTrue((staging / 'subsdk0.patched.bin').is_file())
            self.assertTrue((staging / 'subsdk1.patched.bin').is_file())

    def test_shader_pair_tables_are_packed_without_metal_or_warm(self):
        # #2879：直连 Vulkan 收包从 shaders/direct/ 收 b-<链>-vk/ 离线库与 shader_pairs.tsv / pso_manifest.tsv；
        #   Metal 库（b-<链>-mtl）、旧 warm-vk/、别的文件不进安卓包
        with tempfile.TemporaryDirectory() as temp:
            root = Path(make_pack.synthetic_root(temp)); staging = Path(temp) / 'work/modules'
            libs = root / 'shaders/direct'
            for d in ('b-abc-vk', 'b-abc-mtl', 'warm-vk'):
                (libs / d).mkdir(parents=True)
            for f in ('shader_pairs.tsv', 'pso_manifest.tsv', 'notes.txt'):
                (libs / f).write_text('x\n')
            def rewrite(exefs, out):
                Path(out).mkdir(parents=True, exist_ok=True)
                for module in ['main', 'sdk', 'subsdk0', 'subsdk1']:
                    (Path(out) / (module + '.patched.bin')).write_bytes(b'fixture')
            with patch.object(make_pack, 'rewrite', side_effect=rewrite), \
                 patch.object(make_pack, 'stage_system_data', return_value=None), \
                 patch('vulkan_modules.replaced_modules', return_value=[]), \
                 patch.dict('os.environ', {'S2A_ANDROID_SKIP_APPLE_ARTIFACTS': '1'}):
                def tables():
                    return {k: Path(v) for k, v in make_pack.entries_from_root(str(root), str(staging), direct_vulkan=True)
                            if k.startswith('shaders/direct/')}

                base = tables()
                self.assertEqual(sorted(base), ['shaders/direct/b-abc-vk', 'shaders/direct/pso_manifest.tsv',
                                                'shaders/direct/shader_pairs.tsv'])
                late = libs / 'pso_late.tsv'
                late.write_bytes(b'R\tfixture\n')
                (libs / 'pso_late.tsv.bak').write_bytes(b'not an input')
                self.assertEqual(tables(), {**base, 'shaders/direct/pso_late.tsv': late})
                late.unlink()
                late.mkdir()
                self.assertEqual(tables(), base)


CASES = Path(__file__).with_name("vk_guest_cases.tsv")


def shared_cases():
    """android/tests/vk_guest_cases.tsv：运行时兜底（guest_gl_test.c）跑同一份。→ [(编号, 期望, 有名字串, {模块: (导入, 导出)})]"""
    out = []
    for line in CASES.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        case, expect, has_name, spec = line.split("\t")
        modules = {m: ((), ()) for m in ("main", "subsdk0", "subsdk1", "sdk")}
        for part in spec.split(";"):
            name, rest = part.split("=")
            imports, exports = rest.split("/")
            modules[name] = (tuple(filter(None, imports.split(","))), tuple(filter(None, exports.split(","))))
        out.append((case, expect, has_name == "1", modules))
    return out


class SharedCases(unittest.TestCase):
    def run_case(self, has_name, modules):
        images = {}
        for name, (imports, exports) in modules.items():   # 每个模块一份不同的映像字节，main 按用例带不带名字串
            image = name.encode() + (b"\0vkGetInstanceProcAddr\0" if name == "main" and has_name else b"")
            images[image] = rows(imports, exports)
        by_name = {image.split(b"\0")[0].decode(): image for image in images}
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for name in modules:
                (root / name).touch()
            with patch.object(nso_syms, "load", side_effect=lambda p: by_name[Path(p).name]), \
                 patch.object(nso_syms, "dynsyms", side_effect=lambda image: images[image]):
                return replaced_modules(root)

    def test_cases_file_shared_with_runtime(self):
        cases = shared_cases()
        self.assertGreaterEqual(len(cases), 15)
        for case, expect, has_name, modules in cases:
            with self.subTest(case=case):
                # 是不是 Vulkan 客体以 gfx_api 为准（出包分流同一判法）：n 判不成，g 与位图例判成；运行时 *vulkan 同义（guest_gl_test.c）
                main_imports = set(modules["main"][0])
                lookup = gfx_api.vk_lookup(main_imports, has_name,
                                           lambda: ((n, set(e)) for n, (_, e) in sorted(modules.items()) if n != "main"))
                is_vk = gfx_api.vulkan_why(gfx_api.vk_imports(main_imports), "nvnBootstrapLoader" in main_imports, lookup)
                self.assertEqual(bool(is_vk), expect != "n", f"{case}: gfx_api 判 Vulkan={bool(is_vk)}，用例写 {expect}")
                if expect in ("n", "g"):
                    with self.assertRaises(ValueError):
                        self.run_case(has_name, modules)
                else:
                    mask = int(expect, 16)
                    self.assertEqual(sorted(self.run_case(has_name, modules)),
                                     [f"subsdk{i}" for i in range(10) if mask >> i & 1])


if __name__ == "__main__":
    unittest.main()
