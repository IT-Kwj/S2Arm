#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""真回放的属性规范化与页范围。

默认跑正控和两个错误变异。--check-ref <commit> 用旧版本验证工作量断言。
--base <commit> --rounds 21 只替换 rp_state.c 和 rp_buf.c，交替量线程 CPU 时间。
"""
import argparse
import os
from pathlib import Path
import statistics
import subprocess

from rp_rec_mutation_test import CORE, FLAGS, REPO, WEAK
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
import cc_cache  # noqa: E402  变异源文件固定目录（cc_cache.fixed_src_dir：编译缓存的键含源文件路径，临时目录次次不命中）

parser = argparse.ArgumentParser(description=__doc__)
mode = parser.add_mutually_exclusive_group()
mode.add_argument('--base')
mode.add_argument('--check-ref')
parser.add_argument('--rounds', type=int, default=11)
args = parser.parse_args()
os.chdir(REPO)
cc = os.environ.get('CC', 'cc')
flags = [*FLAGS, '-Werror', '-O2', '-DS2A_TEST_ALIAS_POOL', '-DS2A_TEST_REPLAY_PERF',
         '-DS2A_TEST_LOG_SERIAL_SKIP', '-DS2A_TEST_ANDROID_SPLIT', '-DS2A_TEST_SEL_MEMO', '-DS2A_TEST_LRW']
sources = ['graphics/nvn/replay/rp_state.c', 'graphics/nvn/replay/rp_buf.c']


def build(folder, tag, base=None, count=False, edit=None):
    objects = []
    for file in [*CORE, 'graphics/nvn/tests/nvn_clear_view_unused.c', 'graphics/nvn/tests/t_replay_ranges.c']:
        src = Path(file)
        obj = folder / (src.stem + (tag if file in sources else '') + '.o')
        objects.append(obj)
        if obj.exists():
            continue
        if file in sources:
            text = subprocess.check_output(['git', 'show', base + ':' + file], text=True) if base else src.read_text()
            if edit and file == edit[0]:
                _, before, after = edit
                assert text.count(before) == 1, before
                text = text.replace(before, after)
            if count:
                key, name = (('nvn_vattr_fmt_canon(', 'test_formats') if file == sources[0] else
                             ('nvn_dirty_page_size(', 'test_page_sizes'))
                assert key in text
                probe = f'unsigned {name}; static void note_work(void) {{ {name}++; }}\n'
                text = probe + text.replace(key, '(note_work(), ' + key[:-1] + ')(')
            src = folder / (tag + src.name)
            src.write_text(text)
        subprocess.run([cc, *flags, *(['-DCOUNT_WORK'] if count else []), '-c', src, '-o', obj], check=True)
    exe = folder / tag
    subprocess.run([cc, *objects, *WEAK, '-pthread', '-lm', '-o', exe], check=True)
    return exe


with cc_cache.fixed_src_dir('replay-ranges') as temp:
    root = Path(temp)
    if not args.base:
        result = subprocess.run([build(root, 'check', args.check_ref, count=True)])
        if result.returncode or args.check_ref:
            raise SystemExit(result.returncode)
        for tag, edit, target in [
            ('tail', (sources[0], 'i < b->n; i++) changed = attr_group',
                      'i + 1 < b->n; i++) changed = attr_group'), 'rp_S.attr[i].stream == 1'),
            ('end', (sources[1], 'addr + len - 1 - s->page0) >> s->page_shift',
                     'addr - s->page0) >> s->page_shift'), 'mirror[PG] == 0x43'),
        ]:
            exe = build(root, tag, count=True, edit=edit)
            result = subprocess.run([exe], text=True, capture_output=True)
            if result.returncode != 1 or target not in result.stdout:
                raise SystemExit(f'{tag} 未命中指定断言 {target}: {result.stdout[-512:]}')
            print(f'{tag} 命中预期断言 {target}')
        raise SystemExit(0)
    if args.rounds < 1:
        parser.error('rounds must be positive')
    old = build(root, 'base', args.base)
    new = build(root, 'new')
    data = {}
    for i in range(args.rounds + 1):
        row = []
        for exe in (old, new, new, old):
            out = subprocess.check_output([exe], text=True)
            row.append({k: float(v) for k, v in (line.split() for line in out.splitlines())})
        if i:
            for key in row[0]:
                a, b = (row[0][key] + row[3][key]) / 2, (row[1][key] + row[2][key]) / 2
                data.setdefault(key, []).append((a, b, a - b))
                print(f'{i} {key} {a:.5f} {b:.5f} {a - b:.5f}', flush=True)
    for key, rows in data.items():
        a, b, delta = (statistics.median(col) for col in zip(*rows))
        print(f'{key} {a:.3f} -> {b:.3f} ns/op saved={delta:.3f} wins={sum(d>0 for _,_,d in rows)}/{len(rows)}')
