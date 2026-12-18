#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""随包金手指原文放进金手指目录（runtime/src/cpatch.c）：真 cpatch.c（核心 + 两种取法）编进宿主小程序跑。
- 读面版（安卓起局，s2a_cheats_seed_source）：假读面用的名字规则就是 android/native/game_asset_names.h 本身（bridge.cpp read_game_asset 同一份）：
  不在登记表里的名字只按 game_asset_by_rule 读，缺了按 game_asset_optional 分「没有」/「包坏了」。
- 目录版（iOS 目录装载，seed_cheats）：同样四项，保证拆成核心以后 iOS 那条路照旧。
四项（维护方定的）：名单、玩家同名文件不覆盖、玩家删过不放回、内容一样不改时间；另核没有名单、名单里不合规的名字、目标目录看 S2A_CHEATS_DIR。
名字规则两处一致：读面（C 头）、出包（make_pack.CHEAT_NAME）。
负对照：撤掉读面的 cheat-src.* 规则、不认 .deleted、内容一样也重写、不看 S2A_CHEATS_DIR、名单不按 TAB 切，各自红在对应那一项。
"""
from pathlib import Path
import importlib.util
import os
import re
import shutil
import subprocess
import tempfile
import time
import unittest

ANDROID = Path(__file__).resolve().parents[1]
REPO = ANDROID.parent
CPATCH = REPO / 'runtime/src/cpatch.c'
HEADER = ANDROID / 'native/game_asset_names.h'

HARNESS = r'''#include "cpatch.c"
#include "game_asset_names.h"
#include <stdlib.h>
// 宿主屏幕读数的桩（ios/play_layout.m）：Mac 上 __APPLE__ 也成立，-DTARGET_OS_IPHONE=1 时 cpatch.c 里 #if defined(__APPLE__) && TARGET_OS_IPHONE
//   包着的帧率 / 画幅几处会编进来、链接要它们；Linux 上那几处不编，这三个没人用。本测试不走帧率 / 画幅
int s2a_ios_screen_h(void) { return 0; }
double s2a_ios_screen_aspect(void) { return 0; }
int s2a_ios_screen_max_fps(void) { return 60; }
static const char *g_root;   // 起局模块目录（bridge.cpp module_root）
static int fake_read(void *ctx, const char *name, struct s2a_loader_blob *out) {
    (void)ctx; memset(out, 0, sizeof *out);
    if (!game_asset_by_rule(name)) return ENOENT;   // 同 bridge.cpp：不在登记表里的只按名字规则读
    char p[2048]; snprintf(p, sizeof p, "%s/%s", g_root, name);
    FILE *f = fopen(p, "rb");
    if (!f) return game_asset_optional(name) ? ENOENT : EIO;   // 同 bridge.cpp：可选的缺了 = 没有，别的缺了 = 包坏了
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    void *b = malloc(n ? (size_t)n : 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return EIO; }
    fclose(f);
    out->bytes = b; out->length = (size_t)n; out->lease = b; return 0;
}
static void fake_release(void *ctx, struct s2a_loader_blob *b) { (void)ctx; free(b->lease); b->lease = NULL; }
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    g_root = argv[2];
    if (!strcmp(argv[1], "source")) { struct s2a_loader_source s = {0, fake_read, fake_release, 0, 0}; s2a_cheats_seed_source(&s); }
    else seed_cheats(argv[2]);
    return 0;
}
'''

RULE_PROBE = r'''#include "game_asset_names.h"
#include <stdio.h>
int main(void) {
    char line[1024];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        char name[1100]; snprintf(name, sizeof name, "cheat-src.%s", line);
        printf("%d\n", cheat_src_asset_name(name));
    }
    return 0;
}
'''


def compiler():
    for name in (os.environ.get('CC'), 'cc', 'gcc', 'clang'):
        if name and shutil.which(name):
            return name
    raise AssertionError('no C compiler')


def sha(data):
    import hashlib
    return hashlib.sha256(data).hexdigest()


class CheatSeedTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='s2a-cheat-seed-'))
        cls.binary = cls.build(CPATCH.read_text(encoding='utf-8'), HEADER.read_text(encoding='utf-8'), 'real')

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    @classmethod
    def build(cls, cpatch, header, label):
        d = cls.tmp / ('build-' + label)
        d.mkdir()
        (d / 'cpatch.c').write_text(cpatch, encoding='utf-8')
        (d / 'game_asset_names.h').write_text(header, encoding='utf-8')
        (d / 'harness.c').write_text(HARNESS, encoding='utf-8')
        out = d / 'seed'
        subprocess.run([compiler(), '-std=gnu11', '-w', '-DS2A_UNIT_TEST', '-DTARGET_OS_IPHONE=1', '-I' + str(d), '-I' + str(REPO / 'runtime/src'),
                        '-I' + str(REPO / 'runtime/include'), str(d / 'harness.c'), '-o', str(out), '-lm'], check=True)
        return out

    # ---- 场景 ----
    def scene(self, name):
        root = Path(tempfile.mkdtemp(prefix=name + '-', dir=self.tmp))
        mod, target, docs = root / 'modules', root / 'cheats', root / 'docs'
        mod.mkdir()
        docs.mkdir()
        return mod, target, docs

    @staticmethod
    def ship(mod, files, listed=None):
        """模块目录里放随包原文；listed = 名单里写哪些（None = 不写名单）。名单格式同 make_pack.ship_cheats。"""
        for n, data in files.items():
            (mod / ('cheat-src.' + n)).write_bytes(data)
        if listed is not None:
            rows = ''.join('%s\t%s\t%d\n' % (n, sha(files.get(n, b'')), len(files.get(n, b''))) for n in listed)
            (mod / 'cheat-src.list').write_text('# 原文件名\tSHA-256\t字节\n' + rows, encoding='utf-8')

    def run_seed(self, mode, mod, target, docs, binary=None, cheats_dir=True):
        env = dict(os.environ, S2A_DOCS=str(docs))
        env.pop('S2A_CHEATS_DIR', None)
        if cheats_dir:
            env['S2A_CHEATS_DIR'] = str(target)
        run = subprocess.run([str(binary or self.binary), mode, str(mod)], env=env, capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        return run.stdout + run.stderr

    @staticmethod
    def tree(d):
        """目录内容；两份记录按行排序后比（iOS 目录版按 readdir 的顺序记 .packed，顺序不定，原来就这样）。"""
        if not d.is_dir():
            return None
        out = {}
        for p in sorted(d.iterdir()):
            data = p.read_bytes()
            out[p.name] = b''.join(sorted(data.splitlines(keepends=True))) if p.name in ('.packed', '.deleted') else data
        return out

    @staticmethod
    def old(path, seconds=1_000_000_000):
        os.utime(path, (seconds, seconds))

    # ---- 四项 + 另外三项；mode = source（安卓读面）/ dir（iOS 目录） ----
    def check_list(self, mode, binary=None):
        mod, target, docs = self.scene('list-' + mode)
        self.ship(mod, {'a.txt': b'[A]\n1\n', 'b.txt': b'[B]\n2\n', 'extra.txt': b'[X]\n3\n'}, ['a.txt', 'b.txt'] if mode == 'source' else None)
        if mode == 'dir':
            (mod / 'cheat-src.extra.txt').unlink()
        self.run_seed(mode, mod, target, docs, binary)
        got = self.tree(target)
        return got, {'.packed': b'a.txt\nb.txt\n', 'a.txt': b'[A]\n1\n', 'b.txt': b'[B]\n2\n'}

    def check_same_name(self, mode, binary=None):
        mod, target, docs = self.scene('same-' + mode)
        target.mkdir()
        (target / 'a.txt').write_bytes(b'MINE')
        self.old(target / 'a.txt')
        self.ship(mod, {'a.txt': b'[A]\n1\n', 'b.txt': b'[B]\n2\n'}, ['a.txt', 'b.txt'] if mode == 'source' else None)
        self.run_seed(mode, mod, target, docs, binary)
        return (self.tree(target), (target / 'a.txt').stat().st_mtime), \
            ({'.packed': b'b.txt\n', 'a.txt': b'MINE', 'b.txt': b'[B]\n2\n'}, 1_000_000_000)

    def check_deleted(self, mode, binary=None):
        mod, target, docs = self.scene('deleted-' + mode)
        target.mkdir()
        (target / '.packed').write_bytes(b'a.txt\nb.txt\n')
        (target / 'a.txt').write_bytes(b'[A]\n1\n')
        self.ship(mod, {'a.txt': b'[A]\n1\n', 'b.txt': b'[B]\n2\n'}, ['a.txt', 'b.txt'] if mode == 'source' else None)
        self.run_seed(mode, mod, target, docs, binary)
        first = self.tree(target)
        self.run_seed(mode, mod, target, docs, binary)   # 下一局：记进 .deleted 的照样不放
        return (first, self.tree(target)), \
            ({'.deleted': b'b.txt\n', '.packed': b'a.txt\n', 'a.txt': b'[A]\n1\n'},) * 2

    def check_same_content(self, mode, binary=None):
        mod, target, docs = self.scene('content-' + mode)
        target.mkdir()
        (target / '.packed').write_bytes(b'a.txt\nb.txt\n')
        (target / 'a.txt').write_bytes(b'[A]\n1\n')
        (target / 'b.txt').write_bytes(b'[B] old\n')
        for n in ('a.txt', 'b.txt', '.packed'):
            self.old(target / n)
        self.ship(mod, {'a.txt': b'[A]\n1\n', 'b.txt': b'[B]\n2\n'}, ['a.txt', 'b.txt'] if mode == 'source' else None)
        self.run_seed(mode, mod, target, docs, binary)
        stamp = lambda n: (target / n).stat().st_mtime == 1_000_000_000
        # .packed 名单没变就不写：读面版按名单顺序，判得了；iOS 目录版按 readdir 顺序记，顺序一变就重写（原来就这样），不判
        packed = stamp('.packed') if mode == 'source' else True
        return (stamp('a.txt'), stamp('b.txt'), (target / 'b.txt').read_bytes(), packed), (True, False, b'[B]\n2\n', True)

    def check_target(self, mode, binary=None):
        mod, target, docs = self.scene('target-' + mode)
        self.ship(mod, {'a.txt': b'[A]\n1\n'}, ['a.txt'] if mode == 'source' else None)
        self.run_seed(mode, mod, target, docs, binary)
        with_env = (target / 'a.txt').is_file() and not (docs / 'cheats').exists()
        mod2, target2, docs2 = self.scene('docs-' + mode)
        self.ship(mod2, {'a.txt': b'[A]\n1\n'}, ['a.txt'] if mode == 'source' else None)
        self.run_seed(mode, mod2, target2, docs2, binary, cheats_dir=False)
        without = (docs2 / 'cheats' / 'a.txt').is_file() and not target2.exists()
        return (with_env, without), (True, True)

    def test_source_reader(self):
        for name in ('list', 'same_name', 'deleted', 'same_content', 'target'):
            with self.subTest(case=name):
                got, want = getattr(self, 'check_' + name)('source')
                self.assertEqual(got, want)
        # 没有名单：这款没带原文，什么都不动（目录也不建）
        mod, target, docs = self.scene('nolist')
        self.ship(mod, {'a.txt': b'[A]\n1\n'})
        self.run_seed('source', mod, target, docs)
        self.assertFalse(target.exists())
        # 名单里不合规 / 读面不认 / 包里缺的：都不放，也不落到目录外；合规的照放
        mod, target, docs = self.scene('badnames')
        files = {'ok.txt': b'[A]\n1\n', 'sp ace.txt': b'[S]\n1\n'}
        self.ship(mod, files)
        rows = ['../evil.txt', '.hidden.txt', 'a/b.txt', 'sp ace.txt', 'missing.txt', 'ok.txt']
        (mod / 'cheat-src.list').write_text('# 原文件名\tSHA-256\t字节\n' + ''.join('%s\t%s\t0\n' % (r, '0' * 64) for r in rows), encoding='utf-8')
        out = self.run_seed('source', mod, target, docs)
        self.assertEqual(sorted(p.name for p in target.iterdir()), ['.packed', 'ok.txt'])
        self.assertEqual((target / '.packed').read_bytes(), b'ok.txt\n', '读不到的名字不进 .packed')
        self.assertFalse((mod.parent / 'evil.txt').exists())
        self.assertIn('【红】金手指：读随包原文 sp ace.txt 失败', out)   # 读面不认带空格的名字
        self.assertIn('【红】金手指：读随包原文 missing.txt 失败', out)   # 名单里有、包里没有 = 包坏了
        self.assertIn('金手指：随包原文 ok.txt 放进 %s/' % target, out)   # 日志打实际目录（安卓是 S2A_CHEATS_DIR），不写死「文档根」
        print('source reader: list / same name / deleted / same content / S2A_CHEATS_DIR / no list / bad names')

    def test_directory_reader_ios(self):
        for name in ('list', 'same_name', 'deleted', 'same_content', 'target'):
            with self.subTest(case=name):
                got, want = getattr(self, 'check_' + name)('dir')
                self.assertEqual(got, want)
        print('directory reader (iOS): list / same name / deleted / same content / target directory')

    def test_name_rule_agrees(self):
        """读面（C 头）和出包（make_pack.CHEAT_NAME）认的名字一样：进包的读面都认，读面不认的不进包。"""
        names = ['a.txt', '0100ABCDEF012345.txt', '0123456789ABCDEF.cheatsdb.txt', 'A-b_c.TXT', '.hidden.txt', '', 'list', 'sp ace.txt',
                 'a/b.txt', '../x', 'ünï.txt', 'x' * 200, 'x' * 201, '-dash.txt', '_u.txt', 'a..b', 'tab\tx', 'semi;x', '中文.txt']
        d = self.tmp / 'rule'
        d.mkdir(exist_ok=True)
        (d / 'probe.c').write_text(RULE_PROBE, encoding='utf-8')
        subprocess.run([compiler(), '-std=gnu11', '-I' + str(HEADER.parent), str(d / 'probe.c'), '-o', str(d / 'probe')], check=True)
        c = subprocess.run([str(d / 'probe')], input='\n'.join(n.replace('\n', ' ') for n in names) + '\n', capture_output=True, text=True, check=True).stdout.split()
        spec = importlib.util.spec_from_file_location('make_pack', ANDROID / 'tools/make_pack.py')
        make_pack = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(make_pack)
        for n, cv in zip(names, c):
            with self.subTest(name=n):
                self.assertEqual(cv == '1', bool(make_pack.CHEAT_NAME.fullmatch(n)), n)
        print('cheat source name rule: reader header = make_pack (%d names)' % len(names))

    def test_negative_controls(self):
        cpatch, header = CPATCH.read_text(encoding='utf-8'), HEADER.read_text(encoding='utf-8')
        print('【负对照开始】', flush=True)   # 变异按设计红的输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
        self.addCleanup(lambda: print('【负对照结束】', flush=True))
        for label, target, old, new, case in [
            # 撤掉读面的 cheat-src.* 规则（维护方点名）：名单读不到，什么都不放
            ('no-reader-rule', 'header', 'return nro_asset_name(name) || cheat_src_asset_name(name);', 'return nro_asset_name(name);', 'list'),
            # 不认 .deleted：玩家删过的下一局又放回来（#1517）
            ('ignore-deleted', 'cpatch', '    if (act == 2) return 0;   // 玩家删过：不再放\n', '', 'deleted'),
            # 内容一样也重写：时间变了，服务层白重载
            ('rewrite-same', 'cpatch', '        if (cl == len && !memcmp(cur, buf, len)) return;\n', '', 'same_content'),
            # 不看 S2A_CHEATS_DIR：安卓上放到文档根，面板和服务层读不到
            ('ignore-cheats-dir', 'cpatch', '    if (e && *e) { if (snprintf(s->cd', '    if (0 && e && *e) { if (snprintf(s->cd', 'target'),
            # 名单不按 TAB 切：整行当名字，一份都放不进来
            ('list-whole-line', 'cpatch', "const char *tab = memchr(p, '\\t', (size_t)(le - p));", 'const char *tab = NULL;', 'list'),
        ]:
            with self.subTest(mutant=label):
                src = {'cpatch': cpatch, 'header': header}
                self.assertEqual(src[target].count(old), 1, old)
                src[target] = src[target].replace(old, new)
                binary = self.build(src['cpatch'], src['header'], label)
                got, want = getattr(self, 'check_' + case)('source', binary)
                self.assertNotEqual(got, want, label)
                print('  %s → %s 那一项红：%s' % (label, case, str(got)[:120]), flush=True)


if __name__ == '__main__':
    unittest.main()
