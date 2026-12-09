#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/standalone/hmma-gather.sh 运行合成模块和基线判据
"""Exercise HMMA lowering on synthetic SPIR-V."""
import argparse
from collections import Counter
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--shader-tools', type=Path)
parser.add_argument('--cc', default='cc')
parser.add_argument('--baseline', action='store_true')
args = parser.parse_args()

SHADER = """
#version 450
#extension GL_KHR_shader_subgroup_basic : require
layout(local_size_x = 32) in;
layout(std430, set = 1, binding = 0) buffer Output { uint dst[]; };
shared uint tile[256];
int dmsh_hmma16816_f16(int lane, int base, int a0, int a1, int a2, int a3,
                       int b0, int b1, int c0, int c1, out int d1)
{
    int row = lane >> 2, pair = lane & 3;
    tile[base + 8 * row + pair] = uint(a0);
    tile[base + 8 * (row + 8) + pair] = uint(a1);
    tile[base + 8 * row + pair + 4] = uint(a2);
    tile[base + 8 * (row + 8) + pair + 4] = uint(a3);
    tile[base + 128 + 8 * row + pair] = uint(b0);
    tile[base + 128 + 8 * row + pair + 4] = uint(b1);
    tile[base + 192 + 4 * row + pair] = uint(c0);
    tile[base + 192 + 4 * (row + 8) + pair] = uint(c1);
    subgroupMemoryBarrierShared();
    subgroupBarrier();
"""
for q in range(2):
    for j, component in enumerate('xy'):
        acc = f'd{q}{j}'
        SHADER += f'float {acc} = unpackHalf2x16(uint(c{q})).{component};\n'
        for k in range(8):
            SHADER += f"""
            {{
                vec2 a = unpackHalf2x16(tile[base + 8 * (row + {8 * q}) + {k}]);
                vec2 b = unpackHalf2x16(tile[base + 128 + 8 * (2 * pair + {j}) + {k}]);
                {acc} = fma(a.x, b.x, {acc});
                {acc} = fma(a.y, b.y, {acc});
            }}
"""
SHADER += """
    subgroupMemoryBarrierShared();
    subgroupBarrier();
    d1 = int(packHalf2x16(vec2(d10, d11)));
    return int(packHalf2x16(vec2(d00, d01)));
}
void main()
{
    int lane = int(gl_LocalInvocationID.x);
    int row = lane >> 2, pair = lane & 3;
    int a0 = int(packHalf2x16(vec2(row + 1, pair + 1)));
    int a1 = int(packHalf2x16(vec2(row + 9, pair + 2)));
    int a2 = int(packHalf2x16(vec2(row + 2, pair + 3)));
    int a3 = int(packHalf2x16(vec2(row + 10, pair + 4)));
    int b0 = int(packHalf2x16(vec2(row + 1, pair + 1)));
    int b1 = int(packHalf2x16(vec2(row + 2, pair + 2)));
    int second, next;
    int first = dmsh_hmma16816_f16(lane, 0, a0, a1, a2, a3, b0, b1, 0, 0, second);
    int third = dmsh_hmma16816_f16(lane, 0, a0, a1, a2, a3, b0, b1, first, second, next);
    dst[2 * lane] = uint(third);
    dst[2 * lane + 1] = uint(next);
}
"""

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


def compile_module(tmp, shader, precise=False):
    src, binary = tmp / 'source.comp', tmp / 'source.spv'
    src.write_text(shader)
    subprocess.run([tool('glslc'), '--target-env=vulkan1.1', src, '-o', binary], check=True)
    data = binary.read_bytes()
    words = list(struct.unpack_from('<5I', data))
    ops = list(instructions(data))
    tile_semantics = next(operands[1] for op, operands in ops if op == 225)
    add_annotations = precise
    for op, operands in ops:
        if add_annotations and 19 <= op <= 39:
            fmas = [operands[1] for inst, operands in ops if inst == 12 and operands[3] == 50]
            for result in fmas:
                words.extend(((3 << 16) | 71, result, 42))
            add_annotations = False
        if op == 224:
            # Match the translator's tile-only barrier semantics. GLSL defaults to all storage domains.
            operands = (*operands[:2], tile_semantics)
        if op == 5 and struct.pack(f'<{len(operands) - 1}I', *operands[1:]).startswith(b'dmsh_hmma16816_f16('):
            name = b'dmsh_hmma16816_f16\0'.ljust(20, b'\0')
            operands = (operands[0], *struct.unpack('<5I', name))
        words.extend((((len(operands) + 1) << 16) | op, *operands))
    binary.write_bytes(struct.pack(f'<{len(words)}I', *words))
    return binary


with tempfile.TemporaryDirectory() as work:
    tmp = Path(work)
    driver, exe, out = tmp / 'driver.c', tmp / 'rewrite', tmp / 'rewritten.spv'
    driver.write_text(DRIVER)
    baseline = ['-DBASELINE'] if args.baseline else []
    subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', *baseline,
                    '-I', ROOT / 'android/native/nvn', '-I', ROOT / 'graphics/third_party/spirv_cross',
                    driver, '-o', exe], check=True)
    src = compile_module(tmp, SHADER, precise=True)
    subprocess.run([exe, src, out], check=True)
    result = list(instructions(out.read_bytes()))
    counts = Counter(op for op, _ in result)
    assert counts[57] == 0, f'HMMA calls remaining: expected 0, got {counts[57]}'
    vector_types = {a[0] for op, a in result if op == 23 and a[2] == 4}
    vector_loads = sum(1 for op, a in result if op == 61 and a[0] in vector_types)
    assert vector_loads == 8, f'vector loads: expected 8 for two calls sharing A and B, got {vector_loads}'
    assert counts[224] == 2, f'execution barriers: expected 2, got {counts[224]}'
    fmas = {a[1] for op, a in result if op == 12 and a[3] == 50}
    marked = {a[0] for op, a in result if op == 71 and a[1] == 42}
    assert len(fmas) == 128 and fmas == marked, 'NoContraction must follow each FMA'
    for module in (src, out):
        subprocess.run([tool('spirv-val'), '--target-env', 'vulkan1.1', module], check=True)
    changed = compile_module(tmp, SHADER.replace('b0, b1, first', 'b0 + lane, b1, first'))
    subprocess.run([exe, changed, out], check=True)
    variant = list(instructions(out.read_bytes()))
    types = {a[0] for op, a in variant if op == 23 and a[2] == 4}
    loads = sum(1 for op, a in variant if op == 61 and a[0] in types)
    assert loads == 12, f'changed B must reread its four vectors: expected 12 loads, got {loads}'
    subprocess.run([tool('spirv-val'), '--target-env', 'vulkan1.1', out], check=True)
    other = compile_module(tmp, SHADER.replace('tile[256]', 'tile[257]'))
    subprocess.run([exe, other, out], check=True)
    assert other.read_bytes() == out.read_bytes(), 'unrecognized scratch layout was changed'
    print('PASS: shared A/B use 8 vector loads, changed B uses 12, all 128 FMAs keep NoContraction, unaligned input unchanged.')
