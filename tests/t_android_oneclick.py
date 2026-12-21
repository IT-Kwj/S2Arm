#!/usr/bin/env python3
"""Android delivery boundaries without SDK, game files or a device."""
import hashlib
import gzip
import importlib.util
import json
import os
from pathlib import Path
import sys
import subprocess
import struct
import shutil
import tempfile
import unittest
import zipfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
spec = importlib.util.spec_from_file_location('android_oneclick', ROOT / 'pack/targets/android/package.py')
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)


def provider_elf(build_id=b"A" * 20):
    note = struct.pack('<III', 4, len(build_id), 3) + b'GNU\0' + build_id
    header = bytearray(64)
    header[:16] = b'\x7fELF\x02\x01\x01' + b'\0' * 9
    struct.pack_into('<HHIQQQIHHHHHH', header, 16, 3, 183, 1, 0, 64, 0, 0, 64, 56, 1, 0, 0, 0)
    ph = struct.pack('<IIQQQQQQ', 4, 4, 120, 0, 0, len(note), len(note), 4)
    return bytes(header) + ph + note


def write_provider_apk(path, provider):
    with zipfile.ZipFile(path, 'w') as z:
        z.writestr('lib/arm64-v8a/libs2arm_android.so', provider)


# 出包版本（12-03）：这些用例换了假仓库根、全局替身 subprocess.run，packed_by 去跑 git 拿不到结果；版本号算法由 pack/jobs 的单测管，这里给固定值
PACKED_BY = {'packed_by_version': 'v0.0.0-test', 'packed_by_build': '0123456789'[:9]}

class SynthDeterminismTest(unittest.TestCase):
    def test_ngword_gzip_has_stable_header_and_payload(self):
        spec = importlib.util.spec_from_file_location('sysdata_synth', ROOT / 'pack/sysdata_synth.py')
        synth = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(synth)
        files = synth.ngword()
        data = files['ac_0_b1_nx']
        self.assertEqual(data.hex(), '1f8b08000000000002ff63604003ffa180811c408a664632f531a1e86544a29131020000bfa0252ce2000000')
        self.assertEqual(gzip.decompress(data), synth.aho_corasick_empty())
        self.assertEqual(gzip.decompress(files['table_similar_form_nx']), synth.similar_form_table_empty())
        self.assertTrue(all(value[9] == 255 for name, value in files.items() if name != 'version.dat'))


class AndroidDeliveryTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.stage = self.base / 'stage'
        self.stage.mkdir()
        self.apk = self.stage / 'game.apk'
        self.apk.write_bytes(b'fixture-apk')

    def test_patch_environment_cannot_change_child_output(self):
        patch_file = self.base / 'patch.tsv'; patch_file.write_bytes(b'changed')
        source = "import os,pathlib,sys; p=os.environ.get('S2A_CPATCH_TSV'); sys.stdout.buffer.write(b'base'+(pathlib.Path(p).read_bytes() if p else b''))"
        clean = dict(os.environ); clean.pop('S2A_CPATCH_TSV', None)
        dirty = dict(clean, S2A_CPATCH_TSV=str(patch_file), S2A_REWRITER='python',
                     S2A_REWRITER_C='/invalid', S2A_REWRITER_BUNDLED='/invalid', PYTHONPATH='/invalid')
        def child(env):
            return subprocess.check_output([sys.executable, '-I', '-c', source], env=env)
        baseline = child(mod.build_environment(clean))
        self.assertEqual(child(mod.build_environment(dirty)), baseline)
        self.assertNotEqual(child(dirty), baseline)  # removing the whitelist is a real red control

    def test_bundled_python_home_reaches_child_python(self):
        # D-JSCG：Windows 随包 Python 靠 PYTHONHOME / PYTHONNOUSERSITE 定模块路径（嵌入版去了 ._pth）；白名单滤掉后
        #   make_pack 子进程读注册表里另装的 Python，混载别版本的 .pyd 崩溃。期望手写：两项原样到子进程，PYTHONPATH 照旧滤掉
        env = mod.build_environment({'PATH': os.defpath, 'PYTHONHOME': r'E:\S2Arm\Runtime\python', 'PYTHONNOUSERSITE': '1',
                                     'PYTHONPATH': r'C:\Other\Lib'})
        self.assertEqual(env['PYTHONHOME'], r'E:\S2Arm\Runtime\python')
        self.assertEqual(env['PYTHONNOUSERSITE'], '1')
        self.assertNotIn('PYTHONPATH', env)

    def test_release_keystore_override_reaches_host_builder(self):
        keystore = str(self.base / 'custom signing' / 'release.p12')
        base = {'HOME': str(self.base), 'PATH': os.defpath}
        env = mod.build_environment(dict(base, S2ARM_ANDROID_RELEASE_KEYSTORE=keystore,
                                         S2ARM_ANDROID_RELEASE_PASSWORD='must not reach the child'))
        source = ('import os; '
                  'print(os.environ.get("S2ARM_ANDROID_RELEASE_KEYSTORE", "")); '
                  'assert "S2ARM_ANDROID_RELEASE_PASSWORD" not in os.environ')
        self.assertEqual(subprocess.check_output([sys.executable, '-I', '-c', source], env=env, text=True),
                         keystore + '\n')
        self.assertNotIn('S2ARM_ANDROID_RELEASE_KEYSTORE', mod.build_environment(base))

    def test_docker_builder_forwards_direct_backend_to_container(self):
        commands = self.base / 'bin'; commands.mkdir()
        capture = self.base / 'docker-args'
        docker = commands / 'docker'
        docker.write_text('#!/bin/sh\nif [ "$1" = image ]; then exit 0; fi\nprintf "%s\\n" "$@" > "$CAPTURE_PATH"\n')
        docker.chmod(0o755)
        env = dict(os.environ, PATH=str(commands) + ':' + os.defpath, CAPTURE_PATH=str(capture),
                   S2ARM_ANDROID_VK_ENGINE='1', S2ARM_ANDROID_VK_BACKEND='nvk')
        run = subprocess.run(['bash', str(ROOT / 'android/docker/build.sh'), ':app:assembleDebug'],
                             env=env, capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stderr)
        arguments = capture.read_text().splitlines()
        self.assertIn('S2ARM_ANDROID_VK_ENGINE=1', arguments)
        self.assertIn('S2ARM_ANDROID_VK_BACKEND=nvk', arguments)

    def test_gui_bundled_rewriter_is_derived_from_python_runtime_not_environment(self):
        spec = importlib.util.spec_from_file_location('local_rewriter', ROOT / 'pack/rewriter.py')
        rewriter = importlib.util.module_from_spec(spec); spec.loader.exec_module(rewriter)
        runtime = self.base / 'S2Arm.app/Contents/Resources/Runtime'
        py = runtime / 'python/bin/python3'; py.parent.mkdir(parents=True); py.touch()
        binary = runtime / 'bin/s2a-rewrite'; binary.parent.mkdir(parents=True)
        binary.write_text('#!/bin/sh\nexit 0\n'); binary.chmod(0o755)
        stamp = binary.with_name(binary.name + '.source'); stamp.write_text(rewriter.source_digest() + '\n')
        attacker = self.base / 'external-rewriter'; attacker.write_text('#!/bin/sh\nexit 0\n'); attacker.chmod(0o755)
        attacker.with_name(attacker.name + '.source').write_text(rewriter.source_digest() + '\n')
        env = mod.build_environment({'HOME': str(self.base), 'PATH': os.defpath,
                                     'S2A_REWRITER_BUNDLED': str(attacker), 'S2A_REWRITER_C': str(attacker)})
        self.assertNotIn('S2A_REWRITER_BUNDLED', env); self.assertNotIn('S2A_REWRITER_C', env)
        # #1207 复审二轮：local.properties 不进 git archive 导出树——解析出的 SDK
        #   路径必须显式进构建环境，否则非默认 sdk.dir 的用户「验签找得到、构建找不到」。
        bare = {'HOME': str(self.base), 'PATH': os.defpath}
        self.assertEqual(mod.build_environment(bare)['ANDROID_HOME'],
                         mod.android_sdk_home(bare))
        rooted = dict(bare, ANDROID_SDK_ROOT='/opt/custom-sdk')
        self.assertEqual(mod.build_environment(rooted)['ANDROID_HOME'], '/opt/custom-sdk')
        with patch.object(sys, 'executable', str(py)), patch.dict(os.environ, env, clear=True), \
             patch.object(rewriter.subprocess, 'run', side_effect=AssertionError('must not build')):
            self.assertEqual(rewriter.c_path(), binary.resolve())
            stamp.write_text('stale\n')
            with self.assertRaisesRegex(ValueError, 'App.*改写器'):
                rewriter.c_path()
            binary.unlink()
            with self.assertRaisesRegex(ValueError, 'App.*改写器'):
                rewriter.c_path()
        with patch.object(sys, 'executable', str(self.base / 'outside/python3')), patch.dict(os.environ, env, clear=True):
            self.assertIsNone(rewriter.bundled())

    def test_source_ids_follows_symlinks_with_host_file_stat(self):
        sources = self.base / 'sources'; sources.mkdir()
        original = self.base / 'original'; original.write_bytes(b'x' * 2048)
        (sources / 'fixture.nsp').symlink_to(original)
        nxu = self.base / 'nxu'
        nxu.write_text('#!/bin/sh\nprintf "title_id\\t0100000000000000\\n" > "$2/unpack.tsv"\n')
        nxu.chmod(0o755)
        env = dict(os.environ, S2A_NX_UNPACK=str(nxu), S2A_GAME_SRC=str(sources),
                   S2A_SRC_IDS=str(self.base / 'ids.tsv'))
        result = subprocess.run(['bash', '-c', 'source "$1/pack/srcs.sh"; src_ids', 'test', str(ROOT)],
                                env=env, capture_output=True, text=True, check=True)
        row = result.stdout.strip().split('\t')
        self.assertEqual(len(row), 4, result.stderr)
        self.assertEqual(row[1], '2048')
        self.assertEqual(row[2].split('.')[0], str(int(original.stat().st_mtime)))   # 脚本记到纳秒
        self.assertEqual(row[3], '0100000000000000')
        self.assertEqual(result.stderr, '')

    def test_host_cores_and_memory_produce_positive_parallelism(self):
        env = {k:v for k,v in os.environ.items() if k not in {'S2A_JOBS', 'S2A_CPU_BAKE', 'S2A_MEM_TOTAL_GB', 'S2A_MEM_BAKE_GB'}}
        env.pop('S2A_LANES', None); lanes = self.base / 'lanes'; lanes.mkdir(exist_ok=True)
        env.update(S2A_MACHINE_NO_LOCAL='1', S2A_CORES_QUIET='1', S2A_LANE_DIR=str(lanes))   # 钉死同机道数与负载（#1247），不往真实 ~/.s2a/lanes 登记
        result = subprocess.run(['bash', '-c', 'source "$1/tools/cores.sh"; s2a_cores; printf "%s %s\\n" "$S2A_JOBS" "$S2A_CPU_BAKE"', 'test', str(ROOT)],
                                env=env, capture_output=True, text=True, check=True)
        values = [int(x) for x in result.stdout.split()]
        self.assertEqual(len(values), 2, result.stderr)
        self.assertGreater(values[0], 0); self.assertGreater(values[1], 0)
        self.assertLessEqual(values[1], values[0])
        self.assertEqual(result.stderr, '')

    def test_build_tree_stays_docker_visible_on_mac(self):
        # Mac 上 docker 缺省只挂家目录：输出在外接盘时源码临时树放家目录下；Linux / 输出本在家目录下则不变（10-31 出包退出码 125）
        home = self.base / 'home'; home.mkdir()
        ssd = self.base / 'Volumes/SSD/out'; ssd.mkdir(parents=True)
        inside = home / 'out'; inside.mkdir()
        self.assertEqual(mod.build_parent(ssd, home, 'Darwin'), home / '.cache/s2arm-android-build')
        self.assertTrue((home / '.cache/s2arm-android-build').is_dir())
        self.assertEqual(mod.build_parent(inside, home, 'Darwin'), inside)
        self.assertEqual(mod.build_parent(ssd, home, 'Linux'), ssd)

    def fake_pack(self, out):
        """make_pack 输出同形的包（期望手写）：原始资源 + 派生件 + modules/，index.tsv 列全部文件"""
        files = {'exefs/main.npdm': b'npdm', 'ctl/control.nacp': b'nacp', 's2a_caps.tsv': b'plat\tandroid\n',
                 'modules/main.patched.bin': b'main-module', 'modules/main.fixups.tsv': b'# TARGET\tandroid\n'}
        rows = []
        for rel, data in sorted(files.items()):
            (out / rel).parent.mkdir(parents=True, exist_ok=True); (out / rel).write_bytes(data)
            rows.append(f'{rel}\t{len(data)}\t{hashlib.sha256(data).hexdigest()}\n')
        (out / 'index.tsv').write_text(''.join(rows))
        (out / 'game-build-artifact.json').write_text(json.dumps({'titleId': '0100000000000000'}))
        (out / 'manifest.json').write_text('{}')

    def run_package(self, product, engine=None, backend='docker', img_dir=None, consume=False, **env):
        """package() 全程：子进程换替身（make_pack 出同形包、describe 写描述符），pack/img.py 用真的"""
        repo = self.base / 'repo'; repo.mkdir(exist_ok=True)
        calls = []; exported = []
        def export(destination, env=None):
            shutil.copytree(repo, destination); exported.append(destination)
        def run(args, **kwargs):
            args = list(map(str, args)); calls.append((args, dict(kwargs.get('env', {}))))
            if len(args) > 1 and args[1].endswith('make_pack.py') and '--attach-graphics' not in args:
                Path(args[2]).mkdir(); self.fake_pack(Path(args[2]))
            elif len(args) > 1 and args[1].endswith('direct_library.py'):
                Path(args[-1]).write_text('{}')
            return subprocess.CompletedProcess(args, 0)
        img_spec = importlib.util.spec_from_file_location('android_oneclick_img', ROOT / 'pack/img.py')
        img = importlib.util.module_from_spec(img_spec); img_spec.loader.exec_module(img)
        with patch.object(mod, 'ROOT', repo), patch.object(mod, 'export_sources', side_effect=export), \
             patch.object(mod, 'build_backend', return_value=backend), patch.object(mod, 'packed_by', return_value=PACKED_BY), \
             patch.object(mod, 'load_img', return_value=img), patch.dict(os.environ, env), \
             patch.object(mod.subprocess, 'run', side_effect=run):
            result = mod.package(product, self.base / 'out', engine, img_dir, consume)
        return result, calls, exported

    def test_img_dir_writes_image_in_place_with_same_bytes(self):
        # 手机上出包（--img-dir + --consume）：game.img 直接写进给定目录（交付在那里同目录改名，不再拷），pack/ 里不再有它；
        #   期望手写：两次出包的 game.img 逐字节相同、result 的 img 指向给定目录，边写边腾后 pack/ 里不剩原始资源
        product = self.product()
        first, _, _ = self.run_package(product)
        want = Path(first['img']).read_bytes()
        target = self.base / 'media/.importing'
        result, _, _ = self.run_package(product, img_dir=target, consume=True)
        pack = Path(result['pack'])
        self.assertEqual(result['img'], str(target.resolve() / 'game.img'))
        self.assertEqual(Path(result['img']).read_bytes(), want)
        self.assertEqual(sorted(p.relative_to(pack).as_posix() for p in pack.rglob('*') if p.is_file()),
                         ['game-build-artifact.json', 'index.tsv', 'manifest.json', 's2a_caps.tsv'])

    def product(self):
        product = self.base / 'out/roots/product'; product.mkdir(parents=True, exist_ok=True)
        (product / 'unpack.tsv').write_text('title_id\t0100000000000000\n')
        return product

    def test_pipeline_runs_real_entry_points_and_publishes_only_complete_delivery(self):
        product = self.product()
        old = self.base / 'out/android-delivery/pack'; old.mkdir(parents=True); (old / 'stale').write_text('old')
        result, calls, exported = self.run_package(product, S2A_REWRITE_SPIN='1', S2A_CPATCH_TSV='/malicious/patch', S2A_REWRITER='python',
                                                   S2A_REWRITER_C='/malicious/rewrite', PYTHONPATH='/malicious/imports')
        delivery = (self.base / 'out/android-delivery').resolve()
        self.assertEqual(result, {'program': str(delivery / 'program'), 'pack': str(delivery / 'pack'), 'img': str(delivery / 'pack/game.img')})
        self.assertEqual(sorted(p.name for p in delivery.iterdir()), ['pack', 'program'])   # 上一轮的交付整份换掉，不留旧文件
        self.assertEqual(sorted(p.relative_to(delivery / 'program').as_posix() for p in (delivery / 'program').rglob('*') if p.is_file()),
                         ['main.fixups.tsv', 'main.patched.bin'])   # program/ 直放模块：手机导入落到版本目录 modules/
        pack = delivery / 'pack'
        self.assertEqual(sorted(p.relative_to(pack).as_posix() for p in pack.rglob('*') if p.is_file()),
                         ['game-build-artifact.json', 'game.img', 'index.tsv', 'manifest.json', 's2a_caps.tsv'])
        row = lambda k, v: f'{k}\t{len(v)}\t{hashlib.sha256(v).hexdigest()}\n'
        raw = row('ctl/control.nacp', b'nacp') + row('exefs/main.npdm', b'npdm')
        pid = hashlib.sha256(raw.encode()).hexdigest()   # .img 资源包号 = 派生件以外各行的 sha256（期望手写，同 iOS pack/img.py image_id）
        img = (pack / 'game.img').read_bytes()
        self.assertEqual((img[:8], img[32:96].rstrip(b'\0').decode()), (b'S2AIMG01', pid))
        self.assertIn(b'npdm', img); self.assertNotIn(b'plat\tandroid', img); self.assertNotIn(b'main-module', img)
        # index.tsv = 手机版本目录里的全部文件：模块行 + 原始资源与派生件 + game.img 那行（字节数、资源包号）
        want = (row('modules/main.fixups.tsv', b'# TARGET\tandroid\n') + row('modules/main.patched.bin', b'main-module') + raw
                + row('s2a_caps.tsv', b'plat\tandroid\n') + f'game.img\t{len(img)}\t{pid}\n')
        index = (pack / 'index.tsv').read_text()
        self.assertEqual(index, want)
        manifest = json.loads((pack / 'manifest.json').read_text())
        self.assertEqual((manifest['version'], manifest['index_sha256'], manifest['files']), (2, hashlib.sha256(want.encode()).hexdigest(), 6))
        artifact = json.loads((pack / 'game-build-artifact.json').read_text())
        self.assertEqual((artifact['romfs'], artifact['contentRoot']), ('game.img', 'sha256-' + hashlib.sha256(want.encode()).hexdigest()))
        pack_calls = [(cmd, env) for cmd, env in calls if len(cmd) > 1 and cmd[1].endswith('make_pack.py')]
        # 一遍出包（12-05）：make_pack 只出一遍包，第二次调用只是往同一份包上挂描述符；describe 读这份包、不重算摘要
        self.assertEqual(len(pack_calls), 2)
        self.assertIn('--root', pack_calls[0][0]); self.assertNotIn('--attach-graphics', pack_calls[0][0])
        self.assertIn('--attach-graphics', pack_calls[1][0]); self.assertNotIn('--root', pack_calls[1][0])
        self.assertEqual(pack_calls[0][0][2], pack_calls[1][0][2])
        self.assertTrue(all('--direct-vulkan' not in cmd for cmd, _ in pack_calls))   # #48 P5：不是 Vulkan 类就不带
        describe = next(cmd for cmd, _ in calls if len(cmd) > 1 and cmd[1].endswith('direct_library.py') and 'describe' in cmd)
        self.assertIn('--no-byte-check', describe)
        self.assertEqual(describe[describe.index('--pack') + 1], pack_calls[0][0][2])
        self.assertEqual(pack_calls[1][0][pack_calls[1][0].index('--attach-graphics') + 1], describe[describe.index('--descriptor') + 1])
        identity_at = next(i for i, (cmd, _) in enumerate(calls) if cmd[1].endswith('docker/build.sh') and '--direct-identity' in cmd)
        self.assertLess(identity_at, next(i for i, (cmd, _) in enumerate(calls) if cmd is describe))
        self.assertEqual(describe[describe.index('--identity') + 1], str(exported[0] / 'build/android-direct/identity.json'))
        self.assertEqual(pack_calls[1][1]['S2ARM_ANDROID_VK_ENGINE'], '1')
        self.assertEqual(pack_calls[1][1]['S2ARM_ANDROID_VK_BACKEND'], 'nvk')   # 缺省出新回放层
        make_env = pack_calls[0][1]
        self.assertEqual((make_env['S2A_REWRITE_SPIN'], make_env['S2A_ANDROID_SKIP_APPLE_ARTIFACTS']), ('0', '1'))
        self.assertEqual([e.get('PYTHONUNBUFFERED') for _, e in pack_calls], ['1', '1'])   # make_pack 输出不缓冲：android.log 逐行实时到达
        for forbidden in ('S2A_CPATCH_TSV', 'S2A_REWRITER', 'S2A_REWRITER_C', 'PYTHONPATH', 'S2ARM_ANDROID_GAME_DIR'):
            self.assertNotIn(forbidden, make_env)
        # 不再有每款 APK：不跑 Gradle 组装、不跑 game_apk.py、不组装 / 签名
        flat = [a for cmd, _ in calls for a in cmd]
        self.assertFalse([a for a in flat if a.startswith(':app:') or a.endswith(('game_apk.py', 'apk_assemble.py', 'apk_sign.py'))])
        self.assertEqual([p.name for p in (self.base / 'out').glob('.android-*')], ['.android-oneclick.lock'])   # 临时构建 / 交付目录都已收走
        self.assertFalse((self.base / 'out/.android-delivery.old').exists())

    def test_engine_identity_skips_source_export_and_builders(self):
        product = self.product()
        engine = self.base / 'engine'; engine.mkdir(); (engine / 'identity.json').write_text('{}')
        result, calls, exported = self.run_package(product, engine=engine)
        self.assertTrue(Path(result['pack'], 'game.img').is_file())
        self.assertEqual(exported, [])
        self.assertFalse([cmd for cmd, _ in calls if cmd[0] == 'bash'])   # 不导出源码、不跑构建器
        describe = next(cmd for cmd, _ in calls if len(cmd) > 1 and cmd[1].endswith('direct_library.py'))
        self.assertEqual(describe[describe.index('--identity') + 1], str(engine.resolve() / 'identity.json'))
        # 负对照：引擎目录缺 identity.json → 出包前就红，不悄悄改走源码现算
        print('【负对照开始】', flush=True)   # 按设计红的反证输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
        self.addCleanup(print, '【负对照结束】', flush=True)
        (engine / 'identity.json').unlink()
        with self.assertRaisesRegex(ValueError, 'identity.json'):
            self.run_package(product, engine=engine)

    def test_split_program_moves_modules_and_rebinds_index(self):
        pack = self.base / 'made'; pack.mkdir(); self.fake_pack(pack)
        self.assertEqual([r[0] for r in mod.split_program(pack, self.base / 'program')], ['modules/main.fixups.tsv', 'modules/main.patched.bin'])
        self.assertEqual((self.base / 'program/main.patched.bin').read_bytes(), b'main-module')
        self.assertFalse((pack / 'modules').exists())
        index = (pack / 'index.tsv').read_text()
        self.assertEqual(json.loads((pack / 'manifest.json').read_text())['index_sha256'], hashlib.sha256(index.encode()).hexdigest())
        self.assertEqual([l.split('\t')[0] for l in index.splitlines()], ['ctl/control.nacp', 'exefs/main.npdm', 's2a_caps.tsv'])
        # 负对照：模块字节与 index 不符 → 红，不挪
        print('【负对照开始】', flush=True)   # 按设计红的反证输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
        self.addCleanup(print, '【负对照结束】', flush=True)
        bad = self.base / 'bad'; bad.mkdir(); self.fake_pack(bad)
        (bad / 'modules/main.patched.bin').write_bytes(b'tampered')
        with self.assertRaisesRegex(ValueError, 'index.tsv'):
            mod.split_program(bad, self.base / 'program2')
        self.assertTrue((bad / 'modules').is_dir())

    def test_split_program_survives_windows_held_module_files(self):
        # #2651：Windows 上 modules/ 里刚读过的文件被杀软 / 索引开着时，整目录改名报 WinError 5，扫完放开。
        #   在 Mac 上模拟：目录改名（os.replace / os.rename）前两次抛 PermissionError(winerror=5)，第三次放行。
        #   期望（手写）：按 #361 退避重试后挪成 program/；一直不放 → 报出哪个目录被占、怎么办，modules/ 原样不动
        import types
        real_replace, real_rename = os.replace, os.rename
        held = [2]
        def refusing(real):
            def move(src, dst, *a, **k):
                if os.path.isdir(src) and held[0]:
                    held[0] -= 1
                    e = PermissionError(13, '拒绝访问。'); e.winerror = 5
                    raise e
                return real(src, dst, *a, **k)
            return move
        pack = self.base / 'made'; pack.mkdir(); self.fake_pack(pack)
        with patch.object(os, 'replace', refusing(real_replace)), patch.object(os, 'rename', refusing(real_rename)), \
             patch.object(mod.dirrename(), 'os', types.SimpleNamespace(name='nt')), patch.object(mod.dirrename().time, 'sleep', lambda s: None):
            mod.split_program(pack, self.base / 'program')
            self.assertEqual(held, [0])
            self.assertEqual((self.base / 'program/main.patched.bin').read_bytes(), b'main-module')
            self.assertFalse((pack / 'modules').exists())
            # 负对照：占用一直不放 → 有界重试后报红，写明目录、不吞
            print('【负对照开始】', flush=True)   # 按设计红的反证输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
            self.addCleanup(print, '【负对照结束】', flush=True)
            stuck = self.base / 'stuck'; stuck.mkdir(); self.fake_pack(stuck)
            held[0] = 10 ** 6
            with self.assertRaisesRegex(PermissionError, '杀毒软件'):
                mod.split_program(stuck, self.base / 'program2')
            self.assertTrue((stuck / 'modules/main.patched.bin').is_file())

    def vulkan_probe(self, mapping):
        """#48 P5：真的 android/tools/vulkan_modules.py，只把读 NSO 符号表换成给定的导入 / 导出（期望值按 vulkan_modules 的规则手写）。"""
        sys.path.insert(0, str(ROOT / 'graphics/nvn/tools'))
        try:
            import nso_syms
        finally:
            sys.path.pop(0)
        product = Path(tempfile.mkdtemp(dir=self.base)) / 'probe'   # 每次一个新产物根
        if mapping is not None:
            (product / 'exefs').mkdir(parents=True)
            for name in mapping:
                (product / 'exefs' / name).touch()
        else:
            product.mkdir()
        rows = lambda imports=(), exports=(): [(n, False, 1) for n in imports] + [(n, True, 1) for n in exports]
        table = {name: rows(*value) for name, value in (mapping or {}).items()}
        with patch.object(nso_syms, 'load', side_effect=lambda path: table[Path(path).name]), \
             patch.object(nso_syms, 'dynsyms', side_effect=lambda data: data):
            return mod.direct_vulkan_candidate(product, ROOT / 'android/tools')

    def test_direct_vulkan_candidate_follows_vulkan_modules(self):
        self.assertEqual(self.vulkan_probe(None), (False, ''))   # 没有 exefs：不判
        self.assertEqual(self.vulkan_probe({'main': (['nvnBootstrapLoader'],)}),
                         (False, 'ValueError: direct Vulkan requires a Vulkan guest (gfx_api: static vk* imports or LookupSymbol by name)'))
        vulkan = {'main': (['vkCreateInstance'],),
                  'subsdk0': (['vk_icdGetInstanceProcAddr'], ['vkGetInstanceProcAddr']),
                  'subsdk1': ((), ['vk_icdGetInstanceProcAddr'])}
        self.assertEqual(self.vulkan_probe(vulkan), (True, ''))
        # 驱动顺带给别的模块提供非 Vulkan 函数：换掉它会丢导入，不能走直连
        helper = dict(vulkan, main=(['vkCreateInstance', 'drv_helper'],), subsdk1=((), ['vk_icdGetInstanceProcAddr', 'drv_helper']))
        self.assertEqual(self.vulkan_probe(helper), (False, 'ValueError: driver supplies non-Vulkan imports: drv_helper'))

    def pack_calls_until_describe(self, candidate):
        """跑 package() 到挂描述符那次 make_pack（NVN 款）或拆程序（Vulkan 款不挂）为止（之后的构建与本项无关），返回 make_pack 的命令行与打印。"""
        repo = self.base / 'repo'; repo.mkdir(exist_ok=True)
        product = self.base / 'out/roots/product'
        (product / 'exefs').mkdir(parents=True, exist_ok=True)
        calls = []
        class Done(Exception):
            pass
        def run(args, **kwargs):
            args = list(map(str, args))
            if '--direct-identity' in args:
                return subprocess.CompletedProcess(args, 0)
            if args[1].endswith('make_pack.py'):
                calls.append(args)
                if '--attach-graphics' not in args:
                    Path(args[2]).mkdir()
                if len(calls) == 2:
                    raise Done
            elif args[1].endswith('direct_library.py'):
                Path(args[-1]).write_text('{}')
            return subprocess.CompletedProcess(args, 0)
        printed = []
        with patch.object(mod, 'ROOT', repo), \
             patch.object(mod, 'export_sources', side_effect=lambda destination, env=None: shutil.copytree(repo, destination)), \
             patch.object(mod, 'build_backend', return_value='docker'), patch.object(mod, 'packed_by', return_value=PACKED_BY), \
             patch.object(mod, 'direct_vulkan_candidate', return_value=candidate) as probe, \
             patch.object(mod, 'split_program', side_effect=Done), \
             patch('builtins.print', side_effect=lambda *a, **k: printed.append(' '.join(map(str, a)))), \
             patch.object(mod.subprocess, 'run', side_effect=run):
            with self.assertRaises(Done):
                mod.package(product, self.base / 'out')
        self.assertEqual(probe.call_args[0][0], product.resolve())   # 判的是这款游戏的产物根
        return calls, printed

    def test_vulkan_game_pack_carries_direct_vulkan_without_nvn_descriptor(self):
        calls, printed = self.pack_calls_until_describe((True, ''))
        # #3283：Vulkan 款只出一遍包、带 direct-vulkan.txt，不挂 NVN 直连描述符（挂了运行时会冻结 NVN 直连、vk-direct 走不到，全黑）
        self.assertEqual(len(calls), 1)
        self.assertIn('--direct-vulkan', calls[0])
        self.assertNotIn('--attach-graphics', calls[0])
        self.assertTrue(any('direct-vulkan.txt' in line for line in printed))
        self.assertTrue(any('不挂 NVN 直连描述符' in line for line in printed))

    def test_nvn_game_pack_attaches_descriptor_to_the_same_pack(self):
        calls, _ = self.pack_calls_until_describe((False, 'ValueError: direct Vulkan requires a Vulkan guest (gfx_api: static vk* imports or LookupSymbol by name)'))
        # 一遍出包（12-05）：第二次调用只往同一份包上挂描述符，不再出包、不带出包参数
        self.assertEqual(len(calls), 2)
        self.assertEqual((calls[1][2], '--attach-graphics' in calls[1], '--direct-vulkan' in calls[1]), (calls[0][2], True, False))

    def test_refused_vulkan_game_packs_as_before_and_says_why(self):
        calls, printed = self.pack_calls_until_describe((False, 'ValueError: driver supplies non-Vulkan imports: drv_helper'))
        self.assertTrue(all('--direct-vulkan' not in cmd for cmd in calls))
        self.assertTrue(any(line.startswith('🟡') and 'drv_helper' in line for line in printed))
        calls, printed = self.pack_calls_until_describe((False, 'ValueError: direct Vulkan requires a Vulkan guest (gfx_api: static vk* imports or LookupSymbol by name)'))
        self.assertTrue(all('--direct-vulkan' not in cmd for cmd in calls))
        self.assertFalse(any('direct-vulkan' in line for line in printed))   # 普通 NVN 款不刷屏

    def test_android_pack_excludes_all_apple_shader_files(self):
        source = ROOT / 'android/tools/make_pack.py'
        spec = importlib.util.spec_from_file_location('android_make_pack', source)
        producer = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(producer)
        root = self.base / 'product'
        for directory in ('exefs', 'romfs', 'ctl', 'shaders'):
            (root / directory).mkdir(parents=True)
        (root / 'exefs/main.npdm').touch()
        (root / 'ctl/control.nacp').touch()
        # B requires refresh-prepared system data. Use the shared ID list so
        # this shader fixture follows the same contract as the real producer.
        ids = subprocess.check_output([sys.executable, str(ROOT / 'pack/sysdata_synth.py'), '--ids'], text=True).split()
        self.assertTrue(ids)
        for sid in ids:
            payload = root / 'systemdata' / sid / 'fixture.bin'
            payload.parent.mkdir(parents=True)
            payload.write_bytes(b'fixture')
        (root / 'shaders/old-metal.metallib').write_bytes(b'fixture')
        (root / 's2a_caps.tsv').write_text('plat\tandroid\nwiden\t1\nfps60\t1\n')
        verified = '0100A3501946E000\t0d9649011312f62e93f6a5673a09d7e9\tmk8d\tandroid\t2026-10-26\tfixture table'
        for name, body in (('widen_enable.handheld.tsv', 'fixture table'), ('widen_full.handheld.tsv', 'fixture table'), ('widen_verified.tsv', verified)):
            (root / name).write_text(body)
        stage = self.base / 'first/modules'; stage.mkdir(parents=True)
        with patch.object(producer, 'rewrite', return_value=None), patch.object(producer, 'stage_address_requirements', return_value='need'), \
             patch.dict(os.environ, {'S2A_ANDROID_SKIP_APPLE_ARTIFACTS': '1'}):
            entries = producer.entries_from_root(str(root), str(stage))
        self.assertFalse(any(name.startswith('shaders/') for name, _ in entries))
        self.assertIn(('s2a_caps.tsv', str(root / 's2a_caps.tsv')), entries)
        library = root / 'shaders/vulkan/direct'; library.mkdir(parents=True)
        (library / 'library.v1.json').write_text('fixture')
        third = self.base / 'third/modules'; third.mkdir(parents=True)
        with patch.object(producer, 'rewrite', return_value=None), patch.object(producer, 'stage_address_requirements', return_value='need'), \
             patch.dict(os.environ, {'S2A_ANDROID_SKIP_APPLE_ARTIFACTS': '1'}):
            entries = producer.entries_from_root(str(root), str(third))
        self.assertEqual([name for name, _ in entries if name.startswith('shaders/')], ['shaders/vulkan/direct'])
        # #1434 新图形层的离线库 shaders/direct/b-<链>-vk 进包；同目录 Apple 的 Metal 库（不带 -vk）不进
        for lib in ('b-0be3f28548fd-vk', 'b-0be3f28548fd'):
            (root / 'shaders/direct' / lib).mkdir(parents=True); (root / 'shaders/direct' / lib / 'lib.idx').write_text('fixture')
        fourth = self.base / 'fourth/modules'; fourth.mkdir(parents=True)
        with patch.object(producer, 'rewrite', return_value=None), patch.object(producer, 'stage_address_requirements', return_value='need'), \
             patch.dict(os.environ, {'S2A_ANDROID_SKIP_APPLE_ARTIFACTS': '1'}):
            entries = producer.entries_from_root(str(root), str(fourth))
        self.assertEqual([name for name, _ in entries if name.startswith('shaders/')],
                         ['shaders/vulkan/direct', 'shaders/direct/b-0be3f28548fd-vk'])
        for name in ('widen_enable.handheld.tsv', 'widen_full.handheld.tsv', 'widen_verified.tsv'):
            self.assertEqual((stage / name).read_text(), (root / name).read_text())
        second_stage = self.base / 'second/modules'; second_stage.mkdir(parents=True)
        with patch.object(producer, 'rewrite', return_value=None), patch.object(producer, 'stage_address_requirements', return_value='need'), \
             patch.dict(os.environ, {'S2A_ANDROID_SKIP_APPLE_ARTIFACTS': '0'}):
            entries = producer.entries_from_root(str(root), str(second_stage))
        self.assertTrue(any(name.startswith('shaders/') for name, _ in entries))
        self.assertTrue((second_stage / 'widen_enable.handheld.tsv').is_file())

    def test_ios_entry_does_not_require_android_target_files(self):
        isolated = self.base / 'apple-engine' / 'pack'
        isolated.mkdir(parents=True)
        shutil.copytree(ROOT / 'pack/jobs', isolated / 'jobs', ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
        shutil.copytree(ROOT / 'pack/contracts', isolated / 'contracts', ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
        (isolated / 'targets').mkdir()
        shutil.copytree(ROOT / 'pack/targets/ios', isolated / 'targets/ios', ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
        # 宿主约定号头文件是苹果引擎的一部分（pack/jobs/host_update.py 导入时读它；Mac 应用随作业层放进 Jobs，引擎快照在 runtime/include）
        (self.base / 'apple-engine/runtime/include').mkdir(parents=True)
        shutil.copy2(ROOT / 'runtime/include/s2a_host_abi.h', self.base / 'apple-engine/runtime/include/s2a_host_abi.h')
        result = subprocess.run([sys.executable, '-I', '-S', str(isolated / 'jobs/target_main.py'), '--help'],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_versioned_android_request_and_target_contract(self):
        from pack.contracts.validate import ContractError, validate
        from pack.targets.android import adapter
        target = json.loads((ROOT / 'pack/targets/android/target.json').read_text())
        validate('target', target)
        request = dict(schema=1, contract='s2a.job-request.v1', operation='android', targetId='android',
                       privateRoot=str(self.base), gameId='0100000000000000', library=str(self.base), libraryId='fixture')
        with patch.object(adapter.platform, 'system', return_value='Darwin'), \
             patch.object(adapter.platform, 'machine', return_value='arm64'):
            adapter.check_request(request)
            with self.assertRaises(ContractError):
                adapter.check_request(dict(request, operation='ipa'))
            with self.assertRaises(ContractError):
                adapter.check_request(dict(request, gameId=''))
        # 玩家机出两件套：不要 Android SDK、不要 .NET SDK（随包工具），Windows 也能出
        self.assertEqual(set(target['host']['requires']['os']), {'macos', 'linux', 'windows'})
        self.assertEqual(set(target['host']['requires']['arch']), {'arm64', 'x64'})
        self.assertEqual(target['host']['requires']['tools'], ['python3'])
        self.assertEqual(target['recipes'][0]['stages'][-1], 'bundle.s2arm')
        for system, machine in [('Linux', 'x86_64'), ('Linux', 'aarch64'), ('Darwin', 'arm64'), ('Windows', 'AMD64')]:
            with self.subTest(system=system, machine=machine), patch.object(adapter.platform, 'system', return_value=system), \
                 patch.object(adapter.platform, 'machine', return_value=machine):
                adapter.check_request(request)
        for system, machine in [('Linux', 'i686'), ('Darwin', 'x86_64'), ('Windows', 'ARM64')]:
            with self.subTest(system=system, machine=machine), patch.object(adapter.platform, 'system', return_value=system), \
                 patch.object(adapter.platform, 'machine', return_value=machine), self.assertRaises(ContractError):
                adapter.check_request(request)

    def test_bundled_engine_includes_android_runtime_and_tools(self):
        # 11-16 安装包瘦身：安卓导出未对玩家开放（启动器回「即将上线」），发版引擎快照不收 android/；开放时加回 INPUTS 并把这里改回 assertIn
        from launchers.macos.bundle_engine import INPUTS
        self.assertNotIn('android', INPUTS)
        self.assertIn('graphics', INPUTS)
        for relative in ('android/docker/build.sh', 'android/docker/Dockerfile',
                         'android/app/build.gradle', 'android/tools/make_pack.py',
                         'android/tools/game_apk.py', 'android/verify-apk.py',
                         'graphics/vulkan/core/DeviceFeatureSnapshot.cs'):
            self.assertTrue((ROOT / relative).is_file(), relative)

    def test_bundled_android_excludes_only_test_trees(self):
        from launchers.macos import bundle_engine
        excluded = ('android/codecs/tests/vectors/tiny.h264',
                    'android/app/src/test/java/Foo.java',
                    'android/app/src/androidTest/java/Foo.java',
                    'android/core-link/runtime-tests/foo.c',
                    'graphics/vulkan/wsi/tests/run.py',
                    'graphics/vulkan/core/cache-tests/fixture.cs')
        # 11-16 起全快照都不收测试树（pack/tests 等，出包流程不跑测试）；根 tests/visual/galrec 出包要读，照收
        excluded += ('pack/tests/fixture.dat', 'pack/jobs/tests/test_x.py', 'graphics/nvn/tests/t_x.c')
        included = ('android/native/selftest.c', 'android/test.sh',
                    'android/codecs/LICENSE', 'graphics/vulkan/core/DeviceFeatureSnapshot.cs',
                    'pack/jobs/core.py', 'tests/visual/galrec/fixture.dat')
        for path in excluded: self.assertFalse(bundle_engine.include_source(Path(path)), path)
        for path in included: self.assertTrue(bundle_engine.include_source(Path(path)), path)

    def test_bundled_fingerprint_ignores_android_test_vectors(self):
        from launchers.macos import bundle_engine
        source = self.base / 'engine'
        prod = source / 'android/native/input.c'; prod.parent.mkdir(parents=True)
        vec = source / 'android/codecs/tests/vectors/fixture.h264'; vec.parent.mkdir(parents=True)
        vk = source / 'graphics/vulkan/core/tests/fixture.cs'; vk.parent.mkdir(parents=True)
        prod.write_text('production'); vec.write_text('first'); vk.write_text('first')
        with patch.object(bundle_engine, 'INPUTS', ['android', 'graphics/vulkan']):
            initial = bundle_engine.source_fingerprint(source)
            vec.write_text('second'); vk.write_text('second')
            self.assertEqual(initial, bundle_engine.source_fingerprint(source))
            prod.write_text('changed')
            self.assertNotEqual(initial, bundle_engine.source_fingerprint(source))

    def test_provider_report_requires_current_game_link_and_matching_binary(self):
        repo = self.base / 'repo'; report = repo / 'android/app/.cxx/core-link-Debug.json'
        report.parent.mkdir(parents=True, exist_ok=True)
        native = repo / 'android/app/build/libs2arm_android.so'
        native.parent.mkdir(parents=True); native.write_bytes(provider_elf())
        write_provider_apk(self.apk, provider_elf())
        doc = dict(provider_role='game', provider_link_complete=True,
                   artifacts=dict(native_library=dict(path='/src/' + str(native.relative_to(repo)),
                       sha256=hashlib.sha256(native.read_bytes()).hexdigest(), build_id='41' * 20)))
        report.write_text(json.dumps(doc))
        with patch.object(mod, 'ROOT', repo):
            mod.verify_game_provider(repo, 0, self.apk)
            native.write_bytes(b'tampered')
            with self.assertRaises(ValueError): mod.verify_game_provider(repo, 0, self.apk)
            with self.assertRaises(ValueError): mod.verify_game_provider(repo, 10**30, self.apk)
            doc['provider_role'] = 'diagnostic'; report.write_text(json.dumps(doc))
            with self.assertRaises(ValueError): mod.verify_game_provider(repo, 0, self.apk)

    def test_host_provider_report_stays_inside_export_and_checks_hash(self):
        repo = self.base / 'repo'; report = repo / 'android/app/.cxx/core-link-Debug.json'
        report.parent.mkdir(parents=True, exist_ok=True)
        native = repo / 'android/app/build/libs2arm_android.so'
        native.parent.mkdir(parents=True); native.write_bytes(provider_elf())
        write_provider_apk(self.apk, provider_elf())
        doc = dict(provider_role='game', provider_link_complete=True,
                   artifacts=dict(native_library=dict(path=str(native),sha256=hashlib.sha256(native.read_bytes()).hexdigest(), build_id='41' * 20)))
        report.write_text(json.dumps(doc))
        mod.verify_game_provider(repo, 0, self.apk, containerized=False)
        outside = self.base / 'outside'; outside.write_bytes(provider_elf())
        doc['artifacts']['native_library']['path'] = str(outside); report.write_text(json.dumps(doc))
        with self.assertRaises(ValueError): mod.verify_game_provider(repo, 0, self.apk, containerized=False)
        doc['artifacts']['native_library']['path'] = str(native); report.write_text(json.dumps(doc))
        native.write_bytes(b'tampered')
        with self.assertRaises(ValueError): mod.verify_game_provider(repo, 0, self.apk, containerized=False)

    def test_apk_provider_build_id_rejects_replacement_and_missing(self):
        repo = self.base / 'repo'
        native = repo / 'android/app/build/libs2arm_android.so'
        native.parent.mkdir(parents=True); native.write_bytes(provider_elf())
        report = repo / 'android/app/.cxx/core-link-Debug.json'
        report.parent.mkdir(parents=True, exist_ok=True)
        identity = dict(path='/src/' + str(native.relative_to(repo)),
                        sha256=hashlib.sha256(native.read_bytes()).hexdigest(), build_id='41' * 20)
        report.write_text(json.dumps(dict(provider_role='game', provider_link_complete=True,
                                          artifacts=dict(native_library=identity))))
        write_provider_apk(self.apk, provider_elf())
        mod.verify_game_provider(repo, 0, self.apk)
        write_provider_apk(self.apk, provider_elf(b'B' * 20))
        with self.assertRaisesRegex(ValueError, 'build.id'):
            mod.verify_game_provider(repo, 0, self.apk)
        write_provider_apk(self.apk, b'not-an-elf')
        with self.assertRaises(ValueError):
            mod.verify_game_provider(repo, 0, self.apk)
        write_provider_apk(self.apk, provider_elf(b''))
        with self.assertRaisesRegex(ValueError, 'build.id'):
            mod.verify_game_provider(repo, 0, self.apk)
        write_provider_apk(self.apk, provider_elf())
        del identity['build_id']
        report.write_text(json.dumps(dict(provider_role='game', provider_link_complete=True,
                                          artifacts=dict(native_library=identity))))
        with self.assertRaises(ValueError):
            mod.verify_game_provider(repo, 0, self.apk)

    def test_linux_backend_needs_docker_command_only(self):
        env = {'ANDROID_HOME': str(self.base / 'sdk'), 'PATH': '/nonexistent'}
        with patch.object(mod.platform, 'system', return_value='Linux'):
            with self.assertRaises(ValueError):
                mod.build_backend(env)
            with patch.object(mod.shutil, 'which', return_value='/bin/docker'), \
                 patch.object(mod.subprocess, 'run', return_value=subprocess.CompletedProcess([], 1)):
                self.assertEqual(mod.build_backend(env), 'docker')   # 不预检 daemon：真跑 docker 时失败报真原因
            with patch.object(mod.shutil, 'which', return_value='/bin/docker'), \
                 patch.object(mod.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0)):
                self.assertEqual(mod.build_backend(env), 'docker')

    def test_native_optimization_check_only_reads_this_build(self):
        """通用 App 构建（engine_template.py）核原生库按优化编译：只认本次构建写的 compile_commands.json"""
        tree = self.base / 'vtree'
        fresh = tree / 'android/app/.cxx/RelWithDebInfo/x/arm64-v8a/compile_commands.json'
        stale = tree / 'android/app/.cxx/Debug/old/arm64-v8a/compile_commands.json'
        for path, cmd in ((fresh, 'clang -O2 -g -DNDEBUG -c bridge.cpp -o CMakeFiles/s2arm_android.dir/native/bridge.cpp.o'),
                          (stale, 'clang -g -c memory.c -o CMakeFiles/s2arm_android_memory.dir/native/memory.c.o')):
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps([dict(file=str(tree / 'android/native/x.c'), command=cmd)]))
        os.utime(stale, ns=(1, 1))
        asm = tree / 'android/app/.cxx/RelWithDebInfo/y/arm64-v8a/compile_commands.json'
        asm.parent.mkdir(parents=True)   # 汇编源不吃 -O，不算未优化
        asm.write_text(json.dumps([dict(file=str(tree / 'android/native/selftest_gate.S'),
            command='clang -g -c selftest_gate.S -o CMakeFiles/s2arm_android.dir/native/selftest_gate.S.o')]))
        mod.verify_native_optimized(tree, 'release', start_ns=10)
        with self.assertRaisesRegex(ValueError, '未按优化编译'):
            mod.verify_native_optimized(tree, 'release')   # 不按时刻过滤就会扫到它：反证过滤真在起作用
        fresh.write_text(json.dumps([dict(file=str(tree / 'android/native/x.c'),
            command='clang -O3 -c bridge.cpp -o CMakeFiles/s2arm_android.dir/native/bridge.cpp.o')]))
        with self.assertRaisesRegex(ValueError, '没带 -DNDEBUG'):
            mod.verify_native_optimized(tree, 'release', start_ns=10)

    def test_failed_build_does_not_replace_previous_delivery(self):
        repo = self.base / 'repo'; repo.mkdir()
        product = self.base / 'out/roots/product'; product.mkdir(parents=True)
        old = self.base / 'out/android-delivery/pack'; old.mkdir(parents=True)
        (old / 'game.img').write_bytes(b'previous')
        with patch.object(mod, 'ROOT', repo), \
             patch.object(mod, 'export_sources', side_effect=lambda destination, env: shutil.copytree(repo, destination)), \
             patch.object(mod, 'packed_by', return_value=PACKED_BY), \
             patch.object(mod.subprocess, 'run', side_effect=subprocess.CalledProcessError(7, ['fixture'])):
            with self.assertRaises(subprocess.CalledProcessError):
                mod.package(product, self.base / 'out')
        self.assertEqual((old / 'game.img').read_bytes(), b'previous')
        self.assertEqual(sorted(p.name for p in (self.base / 'out').iterdir()), ['.android-oneclick.lock', 'android-delivery', 'roots'])

    def test_export_contains_only_committed_sources_and_no_git_directory(self):
        repo = self.base / 'synthetic-repo'; repo.mkdir()
        env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM='1',
                   GIT_AUTHOR_NAME='fixture', GIT_AUTHOR_EMAIL='fixture@example.invalid',
                   GIT_COMMITTER_NAME='fixture', GIT_COMMITTER_EMAIL='fixture@example.invalid')
        def git(*args):
            subprocess.run(['git', '-C', str(repo), *args], env=env, check=True, capture_output=True)
        git('init', '-q', '--template=')
        (repo / 'source.txt').write_text('source')
        git('add', 'source.txt')
        git('-c', 'commit.gpgsign=false', '-c', 'core.hooksPath=/dev/null', 'commit', '-qm', 'fixture')
        (repo / 'untracked-game.bin').write_bytes(b'private fixture')
        out = self.base / 'export'
        with patch.object(mod, 'ROOT', repo):
            mod.export_sources(out, mod.build_environment(os.environ))
        self.assertEqual((out / 'source.txt').read_text(), 'source')
        self.assertFalse((out / 'untracked-game.bin').exists())
        self.assertFalse((out / '.git').exists())
        (repo / 'source.txt').write_text('modified')
        with patch.object(mod, 'ROOT', repo), self.assertRaisesRegex(ValueError, '未提交'):
            mod.export_sources(self.base / 'dirty-export', mod.build_environment(os.environ))
        # 发版快照（根有 engine.json）：打包重签名让已跟踪文件和 HEAD 不同，照样导出，内容是已提交的那份
        (repo / 'engine.json').write_text('{}')
        with patch.object(mod, 'ROOT', repo):
            mod.export_sources(self.base / 'snapshot-export', mod.build_environment(os.environ))
        self.assertEqual((self.base / 'snapshot-export' / 'source.txt').read_text(), 'source')

    def test_game_output_cannot_be_inside_checkout(self):
        repo = self.base / 'repo'; repo.mkdir()
        product = self.base / 'product'; product.mkdir()
        with patch.object(mod, 'ROOT', repo), self.assertRaisesRegex(ValueError, '仓库之外'):
            mod.package(product, repo / 'output')

class SdkDirResolutionTest(unittest.TestCase):
    """#1207 复审三条：sdk.dir 解析只有 package.py:sdk_dir_from_properties 一处。

    语义是 hostenv.sh 原来的口径（Java Properties）：多行时末行生效、值取
    `=` 后整行（路径可含空格）；区别于旧的「第一行、首个非空白词」。
    """
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.props = self.base / 'local.properties'

    def test_missing_file_returns_none(self):
        self.assertIsNone(mod.sdk_dir_from_properties(self.props))

    def test_path_with_spaces_keeps_rest_of_line(self):
        self.props.write_text('sdk.dir=/opt/Android SDK/sdk\n')
        self.assertEqual(mod.sdk_dir_from_properties(self.props),
                         '/opt/Android SDK/sdk')

    def test_last_sdk_dir_line_wins(self):
        self.props.write_text('sdk.dir=/opt/first-sdk\n'
                              'sdk.dir=/opt/second sdk\n')
        self.assertEqual(mod.sdk_dir_from_properties(self.props), '/opt/second sdk')

    def test_value_surrounded_by_whitespace_is_trimmed(self):
        self.props.write_text('  sdk.dir = /opt/sdk  \n')
        self.assertEqual(mod.sdk_dir_from_properties(self.props), '/opt/sdk')

    def test_no_sdk_dir_line_returns_none(self):
        self.props.write_text('other.key=value\n# sdk.dir=/commented-ish\n')
        # 注释行以 # 开头：regex 要求行内 sdk.dir= 前只有空白，不匹配「# sdk.dir=」
        self.assertIsNone(mod.sdk_dir_from_properties(self.props))


if __name__ == '__main__':
    unittest.main()
