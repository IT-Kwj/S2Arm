#!/usr/bin/env python3
"""出包版本 / 运行版本（12-03，同 iOS feat/pack-run-version）安卓出包侧：
  make_pack.py --packed-by-version / --packed-by-build 记进 game-build-artifact.json（过契约）、没给就不写；
  package.write_run_version 在导出源码树写 build/s2a-version.properties，提交号与 git 现算一致；
  package.py 两次 make_pack 都带出包版本参数（第二次那份 artifact 才进包）。
手机侧读法与两行原文由 android/tests/BootContractTest.java、RunVersionTest.java 覆盖。
"""
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import unittest.mock

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT))
from android.contracts.validate import check, load   # noqa: E402

spec = importlib.util.spec_from_file_location('android_package_for_run_version', ROOT / 'pack/targets/android/package.py')
package = importlib.util.module_from_spec(spec)
spec.loader.exec_module(package)
SCHEMA = ROOT / 'android/contracts/game-build-artifact.v1.schema.json'


def make_pack(out, *extra):
    subprocess.run([sys.executable, str(ROOT / 'android/tools/make_pack.py'), str(out), '--synthetic', *extra],
                   check=True, capture_output=True)
    return json.loads((out / 'game-build-artifact.json').read_text(encoding='utf-8'))


class PackRunVersionTest(unittest.TestCase):
    def test_artifact_records_packed_by(self):
        with tempfile.TemporaryDirectory() as tmp:
            art = make_pack(Path(tmp) / 'p', '--packed-by-version', 'v0.6.13-dev+5bcee33', '--packed-by-build', '5bcee33ab')
            self.assertEqual(art['packed_by_version'], 'v0.6.13-dev+5bcee33')
            self.assertEqual(art['packed_by_build'], '5bcee33ab')
            check(art, load(SCHEMA))   # 契约封闭（additionalProperties false）：新字段必须登记，否则这里抛

    def test_artifact_without_packed_by_has_no_fields(self):
        with tempfile.TemporaryDirectory() as tmp:
            art = make_pack(Path(tmp) / 'p')
            self.assertNotIn('packed_by_version', art)
            self.assertNotIn('packed_by_build', art)
            check(art, load(SCHEMA))

    def test_schema_rejects_bad_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            art = make_pack(Path(tmp) / 'p', '--packed-by-build', '5bcee33ab')
        art['packed_by_build'] = 'not-a-commit'
        with self.assertRaises(Exception):
            check(art, load(SCHEMA))

    def test_run_version_file_matches_git(self):
        commit = subprocess.run(['git', '-C', str(ROOT), 'rev-parse', '--short=9', 'HEAD'],
                                capture_output=True, text=True, check=True).stdout.strip()
        with tempfile.TemporaryDirectory() as tmp:
            package.write_run_version(Path(tmp))
            props = dict(line.split('=', 1) for line in (Path(tmp) / 'build/s2a-version.properties').read_text(encoding='ascii').splitlines())
        self.assertEqual(props['commit'], commit)
        # 版本字只在仓库有发版 tag（v<数字>…）时才有；门禁树等不带 tag 的检出里按约定为空（不编一个版本字）
        tagged = any(t[1:2].isdigit() for t in subprocess.run(['git', '-C', str(ROOT), 'tag', '-l', 'v[0-9]*'],
                                                              capture_output=True, text=True, check=True).stdout.split())
        if tagged:
            self.assertTrue(props['displayVersion'].startswith('v'), props)
        else:
            self.assertEqual(props['displayVersion'], '', props)

    def test_app_version_from_display_version(self):
        """通用 App 的 versionName / versionCode（D-79BG：一直是写死的 0.1.0-dev）：期望按 X·1000000 + Y·1000 + Z 手算"""
        self.assertEqual(package.app_version('v0.7.1'), ('0.7.1', 7001))
        self.assertEqual(package.app_version('v0.7.1-dev+1a2b3c4'), ('0.7.1-dev+1a2b3c4', 7001))
        self.assertEqual(package.app_version('v1.2.3'), ('1.2.3', 1002003))
        self.assertIsNone(package.app_version(''))
        self.assertIsNone(package.app_version('dev'))
        codes = [package.app_version(v)[1] for v in ('v0.6.13', 'v0.7.0', 'v0.7.1', 'v0.8.0', 'v1.0.0')]
        self.assertEqual(codes, sorted(codes)); self.assertEqual(len(set(codes)), len(codes))   # 发版越新越大
        with self.assertRaises(ValueError):
            package.app_version('v0.1000.0')

    def test_run_version_file_carries_app_version(self):
        with tempfile.TemporaryDirectory() as tmp, \
             unittest.mock.patch.object(package, 'packed_by', return_value=dict(packed_by_version='v0.7.1', packed_by_build='5bcee33ab')):
            package.write_run_version(Path(tmp))
            props = dict(line.split('=', 1) for line in (Path(tmp) / 'build/s2a-version.properties').read_text(encoding='ascii').splitlines())
        self.assertEqual(props, {'displayVersion': 'v0.7.1', 'commit': '5bcee33ab', 'versionName': '0.7.1', 'versionCode': '7001'})
        with tempfile.TemporaryDirectory() as tmp, \
             unittest.mock.patch.object(package, 'packed_by', return_value=dict(packed_by_build='5bcee33ab')):
            package.write_run_version(Path(tmp))
            props = dict(line.split('=', 1) for line in (Path(tmp) / 'build/s2a-version.properties').read_text(encoding='ascii').splitlines())
        self.assertEqual(props, {'displayVersion': '', 'commit': '5bcee33ab'})   # 没版本字：不写，Gradle 用开发机缺省

    def test_both_make_pack_calls_carry_packed_flags(self):
        src = (ROOT / 'pack/targets/android/package.py').read_text(encoding='utf-8')
        # 每次 make_pack 调用（根包出包 / 挂描述符，多程序合集每支再各两次）的参数表都带出包版本：从 'make_pack.py' 数到这次调用的 check=True
        calls = [part.split('check=True', 1)[0] for part in src.split("'make_pack.py'")[1:]]
        self.assertGreaterEqual(len(calls), 2)
        for call in calls:
            self.assertIn('*packed_flags', call)

    def test_gradle_reads_run_version_file(self):
        gradle = (ROOT / 'android/app/build.gradle').read_text(encoding='utf-8')
        self.assertIn("rootProject.file('../build/s2a-version.properties')", gradle)
        self.assertIn("'S2A_DISPLAY_VERSION'", gradle)
        self.assertIn("'S2A_COMMIT'", gradle)
        self.assertIn("runVersion.getProperty('versionName')", gradle)   # D-79BG：通用 App 的 versionName / versionCode 读同一份
        self.assertIn("runVersion.getProperty('versionCode')", gradle)
        self.assertNotIn("versionName gameDir ? \"${game.version} (S2Arm 0.1.0-dev)\" : '0.1.0-dev'", gradle)


if __name__ == '__main__':
    unittest.main()
