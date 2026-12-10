#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/standalone/hmma-gather.sh 运行；料（真编译器出的计算 SPIR-V）由 android/tests/vk/run.sh 在宿主出到 build/hmma
"""Exercise HMMA lowering on the translator's own dmsh_hmma16816_f16 (DirectCompiler.Tests --emit-hmma).

The rewrite hard-codes the helper's data flow, so it must fire only on the exact helper the translator emits:
a helper that differs in one shift amount, or a scratch block that is not whole 256-word tiles, stays unchanged."""
import argparse
from collections import Counter
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--spirv-dir', type=Path, default=ROOT / 'build/hmma')
parser.add_argument('--shader-tools', type=Path)
parser.add_argument('--cc', default='cc')
parser.add_argument('--baseline', action='store_true')
args = parser.parse_args()

DRIVER = r"""
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#ifndef BASELINE
#include "nvn_vk_hmma_gather.h"
#endif
int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f || fseek(f, 0, SEEK_END)) return 2;
    long bytes = ftell(f);
    if (bytes <= 0 || bytes % 4 || fseek(f, 0, SEEK_SET)) return 2;
    uint32_t *in = malloc((size_t)bytes);
    if (!in || fread(in, 1, (size_t)bytes, f) != (size_t)bytes) return 2;
    fclose(f);
    uint32_t words = (uint32_t)bytes / 4, *out = NULL;
#ifndef BASELINE
    uint32_t sites = 0, out_words = 0;
    out = nvn_vk_hmma_gather(in, words, &out_words, &sites);
    if (out) words = out_words;
#endif
    f = fopen(argv[2], "wb");
    if (!f || fwrite(out ? out : in, 4, words, f) != words || fclose(f)) return 2;
    free(out);
    free(in);
    return 0;
}
"""


def tool(name):
    candidate = args.shader_tools / name if args.shader_tools else None
    if candidate and candidate.is_file():
        return str(candidate)
    path = shutil.which(name)
    if not path:
        parser.error(f'missing {name}; add it to PATH or pass --shader-tools')
    return path


def instructions(data):
    words = struct.unpack(f'<{len(data) // 4}I', data)
    i = 5
    while i < len(words):
        n, op = words[i] >> 16, words[i] & 65535
        yield op, words[i + 1:i + n]
        i += n


def encode(ops, header):
    words = list(header)
    for op, operands in ops:
        words.extend((((len(operands) + 1) << 16) | op, *operands))
    return struct.pack(f'<{len(words)}I', *words)


def helper_range(ops):
    name = b'dmsh_hmma16816_f16\0'
    fid = next(a[0] for op, a in ops if op == 5 and struct.pack(f'<{len(a) - 1}I', *a[1:]).startswith(name))
    begin = next(i for i, (op, a) in enumerate(ops) if op == 54 and a[1] == fid)
    end = next(i for i in range(begin, len(ops)) if ops[i][0] == 56)
    return begin, end


def mutate_shift(data):
    """Same instruction counts, one index changed: lane >> 2 becomes lane >> 1 inside the helper."""
    ops = list(instructions(data))
    consts = {a[1]: (a[0], a[2]) for op, a in ops if op == 43 and len(a) == 3}
    begin, end = helper_range(ops)
    i = next(i for i in range(begin, end) if ops[i][0] == 194)   # OpShiftRightLogical
    a = ops[i][1]
    ctype, value = consts[a[3]]
    other = next(cid for cid, (t, v) in consts.items() if t == ctype and v == 1)
    assert value == 2, f'helper shift: expected lane >> 2, got >> {value}'
    ops[i] = (194, (*a[:3], other))
    return encode(ops, struct.unpack_from('<5I', data))


def mutate_scratch(data):
    """The scratch block is no longer whole 256-word tiles."""
    ops = list(instructions(data))
    by_id = {a[1] if op in (43, 59) else a[0]: (op, a) for op, a in ops if op in (28, 32, 43, 59)}
    var = next(a for op, a in ops if op == 59 and a[2] == 4)   # Workgroup variable
    array = by_id[by_id[var[0]][1][2]][1]
    length = array[2]
    ops = [(op, (a[0], a[1], a[2] + 1)) if op == 43 and a[1] == length else (op, a) for op, a in ops]
    return encode(ops, struct.unpack_from('<5I', data))


def rewrite(tmp, name, data):
    src, dst = tmp / f'{name}.spv', tmp / f'{name}.out.spv'
    src.write_bytes(data)
    subprocess.run([exe, src, dst], check=True)
    return dst.read_bytes()


def check_lowered(name, data, out, want_loads, want_barriers):
    result = list(instructions(out))
    counts = Counter(op for op, _ in result)
    assert counts[57] == 0, f'HMMA calls remaining: expected 0, got {counts[57]}'
    vector_types = {a[0] for op, a in result if op == 23 and a[2] == 4}
    vector_loads = sum(1 for op, a in result if op == 61 and a[0] in vector_types)
    assert vector_loads == want_loads, f'{name}: vector loads: expected {want_loads}, got {vector_loads}'
    assert counts[224] == want_barriers, f'{name}: execution barriers: expected {want_barriers}, got {counts[224]}'
    fmas = {a[1] for op, a in result if op == 12 and a[3] == 50}
    marked = {a[0] for op, a in result if op == 71 and a[1] == 42}
    assert len(fmas) == 128 and fmas == marked, f'{name}: NoContraction must follow each of the 128 FMAs'


material = {name: args.spirv_dir / f'cs_hmma_{name}.spv' for name in ('shared', 'changed', 'wide')}
missing = [str(p) for p in material.values() if not p.is_file()]
if missing:
    parser.error('missing translator material ' + ', '.join(missing) +
                 ' (host: dotnet run --project graphics/tools/direct/tests/compiler -- --emit-hmma build/hmma)')

with tempfile.TemporaryDirectory() as work:
    tmp = Path(work)
    driver, exe = tmp / 'driver.c', tmp / 'rewrite'
    driver.write_text(DRIVER)
    baseline = ['-DBASELINE'] if args.baseline else []
    subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', *baseline,
                    '-I', ROOT / 'android/native/nvn', '-I', ROOT / 'graphics/third_party/spirv_cross',
                    driver, '-o', exe], check=True)
    shared = material['shared'].read_bytes()
    out = rewrite(tmp, 'shared', shared)
    # Two calls sharing A and B: the second reuses A / B, so 8 vector loads and 2 execution barriers (changed B below: 12 and 4)
    check_lowered('shared', shared, out, 8, 2)
    wide = material['wide'].read_bytes()
    check_lowered('wide', wide, rewrite(tmp, 'wide', wide), 8, 2)
    changed = material['changed'].read_bytes()
    check_lowered('changed', changed, rewrite(tmp, 'changed', changed), 12, 4)
    for name in ('shared', 'wide', 'changed'):
        subprocess.run([tool('spirv-val'), '--target-env', 'vulkan1.1', tmp / f'{name}.out.spv'], check=True)
    for name, mutated in (('shift', mutate_shift(shared)), ('scratch', mutate_scratch(shared))):
        subprocess.run([tool('spirv-val'), '--target-env', 'vulkan1.1', '-'], input=mutated, check=True)
        assert rewrite(tmp, name, mutated) == mutated, f'{name}: a helper that is not the translator\'s was rewritten'
    print('PASS: translator helper lowered (shared A/B 8 vector loads, 128-thread group 8, changed B 12; '
          '128 FMAs keep NoContraction); one-shift-different helper and non-256 scratch unchanged.')
