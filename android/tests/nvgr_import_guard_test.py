#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""nvgr_import_nvrmsurface 包装（android/native/nvn/nvgr_import_guard.c）宿主单测及两个负对照。

正向：导入成功输出是原函数写的句柄；失败（-12 不写输出、-22 写了输出）调用方拿到的都是空，不是栈上残值。
负对照：去掉调用前置空（红在「调原函数时输出已为空」）、去掉失败后置空（红在「输出为空」），各自红在对应断言上。
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
compiler = shlex.split(os.environ.get('CC', 'cc'))
source = ROOT / 'android/native/nvn/nvgr_import_guard.c'
test = ROOT / 'android/tests/nvgr_import_guard_test.c'
with tempfile.TemporaryDirectory(prefix='s2a-nvgr-guard-') as tmp:
    tmp = Path(tmp)

    def run(name, src):
        out = tmp / name
        subprocess.run([*compiler, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-DS2A_NVGR_GUARD_TEST=1',
                        str(src), str(test), '-o', str(out)], check=True)
        return subprocess.run([str(out)], text=True, capture_output=True, timeout=30)

    result = run('positive', source)
    print(result.stdout + result.stderr, end='')
    if result.returncode:
        raise SystemExit(f'positive: rc={result.returncode}')
    original = source.read_text()
    pre = '    if (out) { s2a_host_write_hook((uint64_t)(uintptr_t)out, sizeof *out); *out = 0; }\n    uint64_t args[6]'
    post = '    if (out) { s2a_host_write_hook((uint64_t)(uintptr_t)out, sizeof *out); *out = 0; }\n    unsigned long long failures'
    mutations = {
        'no-clear-before-call': (pre, '    uint64_t args[6]', 'g_seen_in == 0'),   # 不置空就分不清原函数写没写
        'no-clear-after-failure': (post, '    unsigned long long failures', 'out == 0'),
    }
    print('【负对照开始】')
    for name, (before, after, expected) in mutations.items():
        if original.count(before) != 1:
            raise SystemExit(f'{name}: mutation anchor missing')
        variant = tmp / f'{name}.c'
        variant.write_text(original.replace(before, after, 1))
        result = run(name, variant)
        output = result.stdout + result.stderr
        if result.returncode == 0 or expected not in output:
            raise SystemExit(f'{name}: negative control missed expected failure: {output}')
        print(f'PASS negative {name}: {output.strip().splitlines()[0]}')
    print('【负对照结束】')
