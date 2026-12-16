#!/usr/bin/env python3
"""多程序合集安卓包（#1545 / #3254）：make_pack 把各支子包嵌进 programs/<n>/、根 artifact 记 programs[]。

只测 make_pack 自己的两步（不出真包、不要游戏数据）：
  program_entries：按包里 programs/<n>/game-build-artifact.json 生成 [{index, artifact, sha256}]；
    序号从 1 连续、子包程序号 = 根 + n、子包不许再带 programs、programs/ 下不许有不连续 / 不认得的目录
  program_packs：--program N=包目录 只收出好的完整包，序号从 1 连续、不重复、不与输出重叠
期望值按规则手写（sha256 用 hashlib 对写进去的字节直接算），不跑被测实现推期望。
"""
import hashlib
import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('android_pack', REPO / 'android/tools/make_pack.py')
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)

ROOT_TITLE = '0100670014482000'


def child_artifact(out, n, title, extra=None):
    data = json.dumps(dict({'version': 1, 'titleId': title}, **(extra or {}))).encode()
    path = Path(out) / 'programs' / str(n) / 'game-build-artifact.json'
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return hashlib.sha256(data).hexdigest()


def full_pack(directory):
    directory = Path(directory)
    directory.mkdir(parents=True)
    (directory / 'manifest.json').write_text(json.dumps({'version': 2}))
    (directory / 'index.tsv').write_text('')
    (directory / 'game-build-artifact.json').write_text('{}')
    return directory


class ProgramEntries(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.out = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def test_none(self):
        self.assertEqual(pack.program_entries(self.out, ROOT_TITLE), [])

    def test_two_programs(self):
        a = child_artifact(self.out, 1, '0100670014482001')
        b = child_artifact(self.out, 2, '0100670014482002')
        self.assertEqual(pack.program_entries(self.out, ROOT_TITLE), [
            {'index': 1, 'artifact': 'programs/1/game-build-artifact.json', 'sha256': a},
            {'index': 2, 'artifact': 'programs/2/game-build-artifact.json', 'sha256': b},
        ])

    def test_wrong_title(self):
        child_artifact(self.out, 1, '0100670014482002')   # 序号 1 却是根 + 2
        with self.assertRaises(SystemExit):
            pack.program_entries(self.out, ROOT_TITLE)

    def test_gap(self):
        child_artifact(self.out, 1, '0100670014482001')
        child_artifact(self.out, 3, '0100670014482003')   # 缺序号 2：programs/3 是不连续的目录
        with self.assertRaises(SystemExit):
            pack.program_entries(self.out, ROOT_TITLE)

    def test_nested(self):
        child_artifact(self.out, 1, '0100670014482001', {'programs': [{'index': 1}]})
        with self.assertRaises(SystemExit):
            pack.program_entries(self.out, ROOT_TITLE)

    def test_stray_directory(self):
        child_artifact(self.out, 1, '0100670014482001')
        (Path(self.out) / 'programs' / 'extra').mkdir()
        with self.assertRaises(SystemExit):
            pack.program_entries(self.out, ROOT_TITLE)


class ProgramPacks(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.base = Path(self.tmp.name)
        self.out = str(self.base / 'out')
        self.one = full_pack(self.base / 'p1')
        self.two = full_pack(self.base / 'p2')

    def tearDown(self):
        self.tmp.cleanup()

    def test_contiguous(self):
        self.assertEqual(pack.program_packs([f'1={self.one}', f'2={self.two}'], self.out),
                         [('programs/1', str(self.one)), ('programs/2', str(self.two))])

    def test_rejects(self):
        for specs in ([f'2={self.two}'],                       # 不从 1 起
                      [f'1={self.one}', f'1={self.two}'],      # 重复
                      [f'x={self.one}'],                       # 序号不是数
                      [f'16={self.one}'],                      # 越界（上限 15）
                      [str(self.one)],                         # 没有 N=
                      [f'1={self.base}']):                     # 不是出好的包
            with self.subTest(specs=specs), self.assertRaises(SystemExit):
                pack.program_packs(specs, self.out)

    def test_overlap(self):
        with self.assertRaises(SystemExit):
            pack.program_packs([f'1={self.one}'], str(self.one / 'inner'))


if __name__ == '__main__':
    unittest.main()
