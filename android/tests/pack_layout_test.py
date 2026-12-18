#!/usr/bin/env python3
"""Synthetic real pack -> NPDM-adjacent requirements -> production layout."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('make_pack', REPO / 'android/tools/make_pack.py')
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)
spec_pkg = importlib.util.spec_from_file_location('android_package', REPO / 'pack/targets/android/package.py')
android_package = importlib.util.module_from_spec(spec_pkg)
spec_pkg.loader.exec_module(android_package)
PROGRAM = '0100000000abcdef'


class PackLayoutTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.root = Path(pack.synthetic_root(str(self.base)))
        self.build = (self.root / 'exefs/main').read_bytes()[0x40:0x50].hex()

    def table(self, alias, heap, program=PROGRAM):
        return f'版本\t2\n程序号\t{program}\n构建号\t{self.build}\n别名区GB\t{alias}\n普通堆MB\t{heap}\n'

    def make(self, suffix=''):
        out = self.base / ('package' + suffix)
        pack.write_pack(str(out), pack.entries_from_root(str(self.root), str(self.base / ('stage' + suffix) / 'modules'), sysdata=''))
        artifact = json.loads((out / 'game-build-artifact.json').read_text())
        npdm = out / artifact['npdm']  # the launch contract, also used by APK source mode
        table = npdm.with_name('addr_need.tsv')
        self.assertTrue(table.is_file(), 'runtime NPDM lost its requirements neighbour')
        self.assertEqual(table.read_bytes(), (out / 'modules/addr_need.tsv').read_bytes())
        index = (out / 'index.tsv').read_bytes()
        self.assertEqual(artifact['contentRoot'], 'sha256-' + hashlib.sha256(index).hexdigest())
        for rel in ['exefs/addr_need.tsv', 'modules/addr_need.tsv']:
            self.assertIn(f'{rel}\t{table.stat().st_size}\t{hashlib.sha256(table.read_bytes()).hexdigest()}\n', index.decode())
        return out, table, artifact

    def layout(self, table, alias, heap, fits, unbounded=False, android=True):
        probe = self.base / 'layout'
        flags = ['-D__ANDROID__'] if android else []
        subprocess.run([os.environ.get('CC', 'cc'), *flags, '-I' + str(REPO / 'runtime/src'), '-I' + str(REPO / 'runtime/include'),
                        str(REPO / 'android/tests/pack_layout_probe.c'), str(REPO / 'runtime/src/layout.c'),
                        '-o', str(probe)], check=True)
        subprocess.run([str(probe), str(table), str(alias), str(heap), str(fits), str(int(unbounded))], check=True)

    def test_input_tables_are_not_used_by_static_collector(self):
        a = self.root / 'addr_need.tsv'
        a.write_text(self.table(63, 32, '0100000000000000'))
        stage = self.base / 'first'; stage.mkdir()
        before = Path(pack.stage_address_requirements(self.root, stage)).read_bytes()
        a.write_text(self.table(4, 6144))
        stage2 = self.base / 'second'; stage2.mkdir()
        after = Path(pack.stage_address_requirements(self.root, stage2)).read_bytes()
        self.assertEqual(before, after)

    def test_default(self):
        _, table, _ = self.make()
        self.layout(table, 63, 3284, 1)   # 别名区未测：72 GiB − 固定 2146 MiB − 堆 3284 MiB = 68298 MiB → 66 GiB，封顶 63

    def test_identity_mismatch_is_red_but_pack_completes(self):
        # 玩家帖：程序（NPDM ACI0）与元数据（NACP 0x3038）来自不同区域的拼装转包。期望手写：打一行【红】写明两个号各来自哪一层，包照常出完
        import contextlib, io
        nacp = bytearray((self.root / 'ctl/control.nacp').read_bytes())
        struct.pack_into('<Q', nacp, 0x3038, 0x0100FE701475A000)
        (self.root / 'ctl/control.nacp').write_bytes(nacp)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            out, _, artifact = self.make()
        self.assertEqual(artifact['titleId'], '0100FE701475A000')
        self.assertIn('【红】程序号对不上：程序本体 exefs/main.npdm（ACI0）是 0100000000ABCDEF，元数据 ctl/control.nacp（0x3038）是 0100FE701475A000', err.getvalue())

    def test_sub_program_takes_npdm_title_quietly(self):
        # 多程序合集（#3254 真文件）：序号 1 的程序本体 ACI0 是应用号 + 1，control 与根共用（应用号）。
        # 期望手写（夹具 NPDM 是 …ABCDEF，control 改成 …ABCDEE）：程序号取 NPDM 的 0100000000ABCDEF（= …ABCDEE + 1），不打「程序号对不上」；12-15 前取的是应用号 …ABCDEE，子包被判成「不是根 + 1」
        import contextlib, io
        nacp = bytearray((self.root / 'ctl/control.nacp').read_bytes())
        struct.pack_into('<Q', nacp, 0x3038, 0x0100000000ABCDEE)
        (self.root / 'ctl/control.nacp').write_bytes(nacp)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            _, _, artifact = self.make()
        self.assertEqual(artifact['titleId'], '0100000000ABCDEF')
        self.assertNotIn('程序号对不上', err.getvalue())

    def test_matching_identity_is_quiet(self):
        import contextlib, io
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.make()
        self.assertNotIn('程序号对不上', err.getvalue())

    def test_allocator_source_line_is_accepted(self):
        # tools/addr_need.py 对静态大区经分配器初始化申请的款多写「大区来源\t分配器初始化」；安卓读表原先当未知字段拒，起局 FATAL
        table = self.base / 'alloc-source.tsv'
        table.write_text(self.table(38, 3284) + '大区来源\t分配器初始化\n')
        self.layout(table, 38, 3284, 0)

    def test_unbounded_preserves_heap_and_full_alias(self):
        table = self.base / 'unbounded.tsv'
        table.write_text(self.table(38, 3284) + '别名区上限\t不定\n上限不定原因\t合成条件提交\n')
        self.layout(table, 63, 3284, 1, unbounded=True)
        self.layout(table, 63, 3284, 1, unbounded=True, android=False)  # CTest 宿主也编译同一布局

    def claim_62_gib(self):
        # Add a real nn::os::AllocateAddressRegion PLT/import and constant call to
        # the rewrite selftest NSO; retain its original EH frame and entry code.
        p = self.root / 'exefs/main'; raw = bytearray(p.read_bytes())
        name = b'_ZN2nn2os21AllocateAddressRegionEPmm'
        struct.pack_into('<i', raw, 0x1104, 0x300)  # MOD0 -> dynamic at 0x1300
        raw[0x1500:0x1500 + len(name) + 2] = b'\0' + name + b'\0'
        struct.pack_into('<IBBHQQ', raw, 0x1618, 1, 0x12, 0, 0, 0, 0)
        struct.pack_into('<QQq', raw, 0x1700, 0x2100, (1 << 32) | 1026, 0)
        for i, (tag, value) in enumerate(((5, 0x1400), (6, 0x1500), (23, 0x1600), (2, 24), (0, 0))):
            struct.pack_into('<qQ', raw, 0x1400 + i * 16, tag, value)
        struct.pack_into('<III', raw, 0x400, 0xD0000010, 0xF9408211, 0xD61F0220)  # plt@0x300 -> got@0x2100
        # AllocateAddressRegion 的尺寸在 x1；只写 x8 不能证明该调用的尺寸有界。
        mov62 = 0xB2400000 | (33 << 16) | (4 << 10) | 0x3E0 | 1
        struct.pack_into('<IIII', raw, 0x300, 0xD65F03C0, mov62, 0x9400003E, 0xD65F03C0)
        p.write_bytes(raw)

    def system_resource(self, size):
        # SystemResourceSize（NPDM META +0x14）：> 0 才有 nn::os 虚拟地址内存（VAMM），AllocateAddressRegion 才会跑；
        # b273f2ef6 起地址需求按它判（tools/addr_need.py npdm_system_resource），合成 NPDM 缺省 0 = VAMM 关
        n = self.root / 'exefs/main.npdm'; raw = bytearray(n.read_bytes())
        self.assertEqual(raw[:4], b'META')
        struct.pack_into('<I', raw, 0x14, size); n.write_bytes(raw)

    def test_static_62_gib_claim(self):
        self.claim_62_gib(); self.system_resource(0x1000000)
        _, table, _ = self.make()
        self.assertNotIn('别名区上限\t不定', table.read_text())
        self.layout(table, 63, 3284, 1)   # 72 GiB − 2146 MiB − 63 GiB = 7070 MiB ≥ 3284：堆不再被挤

    def test_static_62_gib_claim_vamm_off(self):
        # 同一 62 GiB 常量调用，但 SystemResourceSize = 0（VAMM 关，这条调用在真机上是死代码）→ 不算开局占位，落回缺省（预算推出 63 GiB）
        self.claim_62_gib(); self.system_resource(0)
        _, table, _ = self.make()
        self.layout(table, 63, 3284, 1)


    def test_romfs_image_root_packs_the_image(self):
        # 出包缺省 RomFS 不落散文件（8fe66d7fe）：产物根只有标准 RomFS 镜像 romfs.std。镜像用 services/romfs_index --std
        #   （LibHac RomFsBuilder，出包同一个工具）从合成产物根的 romfs/ 建，期望只看夹具本身，不跑被测实现推
        import shlex, shutil as sh
        dotnet = sh.which('dotnet') or (os.path.join(os.environ['DOTNET_ROOT'], 'dotnet') if os.environ.get('DOTNET_ROOT') else None)
        self.assertTrue(dotnet, '建镜像要 dotnet（services/romfs_index）')
        tool = self.base / 'ri'
        built = subprocess.run([dotnet, 'build', str(REPO / 'services/romfs_index'), '-c', 'Release', '-o', str(tool)], capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stdout[-400:])
        romfs, image = self.root / 'romfs', self.root / 'romfs.std'
        want = {f.relative_to(romfs).as_posix(): f.read_bytes() for f in romfs.rglob('*') if f.is_file()}
        image.write_bytes(b'')
        made = subprocess.run([dotnet, str(tool / 'romfs_index.dll'), '--std', str(romfs), '-', str(image), '0'], capture_output=True, text=True)
        self.assertEqual(made.returncode, 0, made.stderr[-400:])
        import shutil
        shutil.rmtree(romfs)
        overlay = self.root / 'ui_overlay' / 'romfs' / 'data'
        overlay.mkdir(parents=True)
        (overlay / 'layout.bin').write_bytes(b'overlay')
        out, _, artifact = self.make('-image')
        self.assertEqual(artifact['romfs'], 'romfs.std', '镜像形态的启动契约指向镜像文件')
        self.assertEqual((out / 'romfs.std').read_bytes(), image.read_bytes(), '镜像原样进包')
        rows = [line.split('\t')[0] for line in (out / 'index.tsv').read_text().splitlines()]
        self.assertFalse([r for r in rows if r.startswith('romfs/')], '镜像形态不再展开 romfs/ 散文件')
        self.assertIn('romfs.std', rows)
        self.assertIn('ui_overlay/romfs/data/layout.bin', rows, '覆盖层放在服务层 OpenStd 读的 ui_overlay/romfs/')
        self.assertTrue(want, '夹具 romfs/ 里有文件')

    def test_directory_root_keeps_romfs_directory(self):
        out, _, artifact = self.make('-dir')
        self.assertEqual(artifact['romfs'], 'romfs')
        self.assertTrue((out / 'romfs').is_dir() and not (out / 'romfs.std').exists())


    def test_launcher_banner_goes_into_pack(self):
        # 启动器交来的游戏库商店横图（S2A_ANDROID_BANNER）：产物根没有 banner.jpg 时进包，手机游戏库页横图优先（GameLibrary.java）
        banner = self.base / 'store-banner.jpg'
        banner.write_bytes(b'\xff\xd8banner')
        from unittest import mock
        with mock.patch.dict(os.environ, {'S2A_ANDROID_BANNER': str(banner)}):
            out, _, _ = self.make('-banner')
        self.assertEqual((out / 'banner.jpg').read_bytes(), banner.read_bytes())
        out, _, _ = self.make('-nobanner')
        self.assertFalse((out / 'banner.jpg').exists(), '没交横图、产物根也没有：包里不放')
        (self.root / 'banner.jpg').write_bytes(b'\xff\xd8root')
        with mock.patch.dict(os.environ, {'S2A_ANDROID_BANNER': str(banner)}):
            out, _, _ = self.make('-rootbanner')
        self.assertEqual((out / 'banner.jpg').read_bytes(), b'\xff\xd8root', '产物根自己的横图优先')

    def test_ondevice_pack_fetches_store_banner(self):
        # 手机出包补取商店横图（#3151 第 3 项）：设备端环境包设 S2A_ANDROID_FETCH_BANNER=1；没有游戏库横图时按
        # ctl/control.nacp 的应用号取一张，写进 S2A_ANDROID_BANNER 交给 make_pack 进包。
        calls = []
        def fetch(tid, dest):
            calls.append(tid)
            Path(dest).parent.mkdir(parents=True, exist_ok=True)
            Path(dest).write_bytes(b'\xff\xd8store-banner')
            return True, '1920x1080 jpeg'
        env = {'S2A_ANDROID_FETCH_BANNER': '1'}
        logs = []
        dest = android_package.fetch_store_banner(self.root, env, self.base / 'banner-out', fetch=fetch, say=logs.append)
        self.assertEqual(calls, ['0100000000ABCDEF'])
        self.assertEqual(Path(env['S2A_ANDROID_BANNER']), dest)
        self.assertEqual(dest.read_bytes(), b'\xff\xd8store-banner')
        self.assertIn('商店横图：0100000000ABCDEF', logs[0])
        # 开关没给（桌面路）不联网、不动 env
        env = {}
        self.assertIsNone(android_package.fetch_store_banner(self.root, env, self.base / 'off', fetch=fetch, say=logs.append))
        self.assertEqual(calls, ['0100000000ABCDEF'])
        self.assertNotIn('S2A_ANDROID_BANNER', env)
        # 启动器已交横图 / 产物根自带 banner.jpg：不再联网
        given = self.base / 'given.jpg'; given.write_bytes(b'x')
        env = {'S2A_ANDROID_FETCH_BANNER': '1', 'S2A_ANDROID_BANNER': str(given)}
        self.assertIsNone(android_package.fetch_store_banner(self.root, env, self.base / 'has-env', fetch=fetch))
        self.assertEqual(calls, ['0100000000ABCDEF'])
        (self.root / 'banner.jpg').write_bytes(b'\xff\xd8root-banner')
        env = {'S2A_ANDROID_FETCH_BANNER': '1'}
        self.assertIsNone(android_package.fetch_store_banner(self.root, env, self.base / 'has-root', fetch=fetch))
        self.assertEqual(calls, ['0100000000ABCDEF'])
        self.assertNotIn('S2A_ANDROID_BANNER', env)
        (self.root / 'banner.jpg').unlink()

    def test_ondevice_pack_banner_fetch_failure_does_not_block_pack(self):
        # 断网 / 异常 / 读不出应用号：只打一行黄字、不回传半成品、env 不设横图，包照常出
        def fails(tid, dest):
            return False, '断网'
        def boom(tid, dest):
            raise OSError('boom')
        logs = []
        env = {'S2A_ANDROID_FETCH_BANNER': '1'}
        out = self.base / 'fail-out'
        out.mkdir(); (out / 'banner.jpg').write_bytes(b'partial')
        self.assertIsNone(android_package.fetch_store_banner(self.root, env, out, fetch=fails, say=logs.append))
        self.assertNotIn('S2A_ANDROID_BANNER', env)
        self.assertFalse((out / 'banner.jpg').exists(), '失败不留半成品')
        self.assertIn('商店横图没取到（断网）', logs[-1])
        out2 = self.base / 'boom-out'
        self.assertIsNone(android_package.fetch_store_banner(self.root, env, out2, fetch=boom, say=logs.append))
        self.assertNotIn('S2A_ANDROID_BANNER', env)
        self.assertIn('OSError: boom', logs[-1])
        empty = self.base / 'no-control'; (empty / 'ctl').mkdir(parents=True)
        self.assertIsNone(android_package.fetch_store_banner(empty, env, self.base / 'no-control-out', fetch=fails, say=logs.append))
        self.assertIn('读不出 ctl/control.nacp', logs[-1])
        # NACP 应用号为 0（合成根改成 0）：不联网、打黄字
        (empty / 'ctl/control.nacp').write_bytes(bytes(0x3040))
        self.assertIsNone(android_package.fetch_store_banner(empty, env, self.base / 'zero-out', fetch=fails, say=logs.append))
        self.assertIn('没有应用号', logs[-1])

if __name__ == '__main__':
    unittest.main()
