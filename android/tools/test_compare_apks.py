#!/usr/bin/env python3
"""Fixture tests for tools/compare_apks.py (#1131 review item 4).

Fake APKs are real zips; `llvm-nm` is a stub script — either echoing a
fixed symbol table (size-delta cases) or `cat`ing the .so so its bytes
*are* the nm output (symbol-set cases). Exercises the owner-approved
criteria: path+size entry comparison, `.so` loadable-image comparison
(strip `.comment`/`.note.*`/symbol tables, then bytes — #1207 review
round 3; raw size deltas become notes only when loadable bytes match),
and sorted full-line dynamic-symbol diffs that keep `U` and duplicates.
"""
import os
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMPARE = HERE / 'compare_apks.py'

NM_CAT = '#!/bin/sh\nexec cat "$2"\n'          # .so bytes == nm output
NM_FIXED = '#!/bin/sh\nprintf "0000000000001234 T stable_sym\\n"\n'


def ndk_tool(name_pattern):
    """Fixture 用的 NDK host 工具；找不到返回 None（用例跳过，不猜第二套路径）。"""
    roots = [os.environ.get(k) for k in ('ANDROID_NDK_HOME', 'ANDROID_HOME', 'ANDROID_SDK_ROOT')]
    roots += [str(Path.home() / 'Library/Android/sdk'), str(Path.home() / 'Android/Sdk')]
    for root in roots:
        if not root:
            continue
        for cand in sorted(Path(root).glob('ndk/*/toolchains/llvm/prebuilt/*/bin/' + name_pattern)):
            if cand.is_file() and os.access(cand, os.X_OK):
                return cand
    return None


class LoadableImageTest(unittest.TestCase):
    """.so 判据是「加载进内存的内容」：去 .comment/.note.*/符号表后逐字节（#1207 复审三轮）。

    真 ELF：NDK clang 出最小 .so；objcopy 给它加第二个 .comment 段（原始大小差，
    加载态相同 → 绿）；或把 .text 抽出来翻一个字节再塞回（原始同大，加载态不同 → 红）。
    """
    def setUp(self):
        self.clang = ndk_tool('aarch64-linux-android*-clang')
        self.nm = ndk_tool('llvm-nm')
        self.objcopy = ndk_tool('llvm-objcopy')
        if not all([self.clang, self.nm, self.objcopy]):
            self.skipTest('NDK clang / llvm-nm / llvm-objcopy 不全')
        self.tmp = tempfile.TemporaryDirectory(prefix='s2a-loadable-test-')
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.so = self.base / 'base.so'
        src = self.base / 'probe.c'
        src.write_text('int s2a_diag_probe(void){return 0x5a;}\n')
        subprocess.run([str(self.clang), '-nostdlib', '-shared', '-o', str(self.so), str(src)],
                       check=True)

    def apk(self, name, so):
        p = self.base / name
        with zipfile.ZipFile(p, 'w') as z:
            z.writestr('classes.dex', b'dex')
            z.writestr('lib/arm64-v8a/liba.so', so.read_bytes())
        return p

    def run_compare(self, left, right):
        return subprocess.run(
            [sys.executable, str(COMPARE), '--left', str(left),
             '--right', str(right), '--nm', str(self.nm)],
            capture_output=True, text=True)

    def test_identical_loadable_images_pass(self):
        r = self.run_compare(self.apk('l.apk', self.so), self.apk('r.apk', self.so))
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_comment_section_only_size_delta_passes(self):
        """同一 .so 加一个 .comment 段：原始大小差，加载态字节相同 → 绿。"""
        blob = self.base / 'comment.txt'
        blob.write_bytes(b'synthetic comment\n')
        padded = self.base / 'padded.so'
        subprocess.run([str(self.objcopy), '--add-section', f'.comment={blob}',
                        str(self.so), str(padded)], check=True)
        self.assertNotEqual(self.so.stat().st_size, padded.stat().st_size)
        r = self.run_compare(self.apk('l.apk', self.so), self.apk('r.apk', padded))
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn('加载态字节相同', r.stdout)

    def test_text_byte_delta_is_red(self):
        """.text 翻一个字节：原始同大，加载态不同 → 红，并列段级定位。"""
        text = self.base / 'text.bin'
        subprocess.run([str(self.objcopy), '--dump-section', f'.text={text}', str(self.so)],
                       check=True)
        data = bytearray(text.read_bytes())
        data[0] ^= 0xFF
        text.write_bytes(bytes(data))
        patched = self.base / 'patched.so'
        subprocess.run([str(self.objcopy), '--update-section', f'.text={text}',
                        str(self.so), str(patched)], check=True)
        r = self.run_compare(self.apk('l.apk', self.so), self.apk('r.apk', patched))
        self.assertEqual(r.returncode, 1)
        self.assertIn('加载态内容不符', r.stderr)


class CompareTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='s2a-compare-test-')
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.nm_cat = self.base / 'nm-cat'
        self.nm_cat.write_text(NM_CAT)
        self.nm_cat.chmod(0o755)
        self.nm_fixed = self.base / 'nm-fixed'
        self.nm_fixed.write_text(NM_FIXED)
        self.nm_fixed.chmod(0o755)
        self.objcopy = self.objcopy_stub("sed -E 's/^[[:xdigit:]]+ //' \"$5\" > \"$6\"")

    def objcopy_stub(self, command):
        path = self.base / 'objcopy'
        path.write_text(f'#!/bin/sh\n{command}\n')
        path.chmod(0o755)
        return path

    def apk(self, name, entries):
        p = self.base / name
        with zipfile.ZipFile(p, 'w') as z:
            for entry, data in entries.items():
                z.writestr(entry, data)
        return p

    def run_compare(self, left, right, nm, objcopy=None):
        return subprocess.run(
            [sys.executable, str(COMPARE), '--left', str(left),
             '--right', str(right), '--nm', str(nm),
             '--objcopy', str(objcopy or self.objcopy)],
            capture_output=True, text=True)

    def test_objcopy_failure_rejects_same_size_different_libraries(self):
        name = 'lib/arm64-v8a/liba.so'
        left = self.apk('l.apk', {name: b'left!'})
        right = self.apk('r.apk', {name: b'right'})
        for command in ('exit 7', 'exit 0', ': > "$6"'):
            with self.subTest(command=command):
                r = self.run_compare(left, right, self.nm_fixed, self.objcopy_stub(command))
                self.assertEqual(r.returncode, 1, r.stderr + r.stdout)
                self.assertIn(f'无法证明加载态一致 {name}', r.stderr)

    def test_failure_reason_names_non_elf_input(self):
        """objcopy 处理不了的原因要说对：输入不是 ELF 时报「输入不是 ELF」，不报成工具不可用；真 ELF 头才报 objcopy 处理失败。"""
        name = 'lib/arm64-v8a/liba.so'
        fail = self.objcopy_stub('exit 7')
        r = self.run_compare(self.apk('l.apk', {name: b'left!'}), self.apk('r.apk', {name: b'right'}), self.nm_fixed, fail)
        self.assertIn(f'无法证明加载态一致 {name}: 输入不是 ELF（left、right', r.stderr)
        self.assertNotIn('不可用', r.stderr)
        elf = {name: b'\x7fELF' + b'\0' * 60}
        r = self.run_compare(self.apk('l2.apk', elf), self.apk('r2.apk', dict(elf)), self.nm_fixed, fail)
        self.assertEqual(r.returncode, 1, r.stderr + r.stdout)
        self.assertIn(f'无法证明加载态一致 {name}: llvm-objcopy 处理失败', r.stderr)

    def test_unwritten_objcopy_output_does_not_reuse_previous_library(self):
        first = 'lib/arm64-v8a/liba.so'
        second = 'lib/arm64-v8a/libb.so'
        left = self.apk('l.apk', {first: b'first', second: b'left!'})
        right = self.apk('r.apk', {first: b'first', second: b'right'})
        objcopy = self.objcopy_stub('if grep -qx first "$5"; then cp "$5" "$6"; fi')
        r = self.run_compare(left, right, self.nm_fixed, objcopy)
        self.assertEqual(r.returncode, 1, r.stderr + r.stdout)
        self.assertIn(f'无法证明加载态一致 {second}', r.stderr)

    def test_identical_passes(self):
        entries = {'classes.dex': b'dex', 'lib/arm64-v8a/liba.so': b'0001 T sym\n'}
        r = self.run_compare(self.apk('l.apk', entries), self.apk('r.apk', dict(entries)),
                             self.nm_cat)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('两路产物等价', r.stdout)
        self.assertIn('字节)', r.stdout)  # reports both APK paths+sizes

    def test_so_size_delta_is_red(self):
        left = self.apk('l.apk', {'classes.dex': b'dex',
                                  'lib/arm64-v8a/liba.so': b'A' * 100})
        right = self.apk('r.apk', {'classes.dex': b'dex',
                                   'lib/arm64-v8a/liba.so': b'A' * 100 + b'pad'})
        r = self.run_compare(left, right, self.nm_fixed, self.objcopy_stub('exit 7'))
        self.assertEqual(r.returncode, 1)
        self.assertIn('.so 体积差 lib/arm64-v8a/liba.so', r.stderr)

    def test_non_so_size_delta_is_red(self):
        left = self.apk('l.apk', {'classes.dex': b'dex!'})
        right = self.apk('r.apk', {'classes.dex': b'dex!!'})
        r = self.run_compare(left, right, self.nm_fixed)
        self.assertEqual(r.returncode, 1)
        self.assertIn('条目大小不符 classes.dex', r.stderr)

    def test_entry_only_on_one_side_is_red(self):
        left = self.apk('l.apk', {'classes.dex': b'dex', 'assets/a.bin': b'a'})
        right = self.apk('r.apk', {'classes.dex': b'dex'})
        r = self.run_compare(left, right, self.nm_fixed)
        self.assertEqual(r.returncode, 1)
        self.assertIn('条目只在 left: assets/a.bin', r.stderr)

    def test_undefined_symbol_line_survives(self):
        """A ` U sym` line (no address column) keeps its type marker."""
        symtab = b'                U undef_sym\n0000000000000001 T def_sym\n'
        entries = {'classes.dex': b'dex', 'lib/arm64-v8a/liba.so': symtab}
        r = self.run_compare(self.apk('l.apk', entries), self.apk('r.apk', dict(entries)),
                             self.nm_cat)
        self.assertEqual(r.returncode, 0, r.stderr)
        other = {'classes.dex': b'dex',
                 'lib/arm64-v8a/liba.so': symtab.replace(b'U undef_sym', b'T undef_sym')}
        r = self.run_compare(self.apk('l2.apk', entries), self.apk('r2.apk', other),
                             self.nm_cat)
        self.assertEqual(r.returncode, 1)
        self.assertIn('动态符号不符', r.stderr)

    def test_symbol_multiplicity_differs_is_red(self):
        """Duplicate symbol lines are preserved: same set ≠ same list."""
        one = {'classes.dex': b'dex',
               'lib/arm64-v8a/liba.so': b'0000000000000001 T dup_sym\n'}
        two = {'classes.dex': b'dex',
               'lib/arm64-v8a/liba.so': (b'0000000000000001 T dup_sym\n'
                                       b'0000000000000002 T dup_sym\n')}
        r = self.run_compare(self.apk('l.apk', one), self.apk('r.apk', two), self.nm_cat)
        self.assertEqual(r.returncode, 1)
        self.assertIn('动态符号不符', r.stderr)

    def test_address_drift_still_equal(self):
        """Addresses are report-only: same type+name, different address → equal."""
        left = {'classes.dex': b'dex',
                'lib/arm64-v8a/liba.so': b'0000000000000001 T sym\n'}
        right = {'classes.dex': b'dex',
                 'lib/arm64-v8a/liba.so': b'00000000abcdef12 T sym\n'}
        r = self.run_compare(self.apk('l.apk', left), self.apk('r.apk', right),
                             self.nm_cat)
        self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__':
    unittest.main()
