#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：android/tests/vk/standalone/shuffle-guard.sh 调它（vk 车道 run.sh 默认档按 standalone/*.sh 逐个跑）
"""Static check of the "shuffles read only active lanes" rewrite; NOT a GPU gate.

Needs a C compiler, glslangValidator (or glslc) and spirv-val (PATH, or --shader-tools).
For each case: compile GLSL, audit the input, rewrite, run spirv-val on the result,
run the 64-lane lowering on the result and spirv-val again, and audit the output.
The audit (independent of the C code) counts shuffles that sit in non-uniform
control flow and whose lane / delta operand is not chosen by a Select on
"source lane active" (LogicalAnd(.., BallotBitExtract)). A rewritten module must
audit 0; shuffles in uniform control flow must be left alone.
Extra SPIR-V files given with --spv are rewritten and checked the same way
(used locally for game-derived modules, which never enter the repository).
"""
import argparse
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
P = argparse.ArgumentParser(description=__doc__)
P.add_argument('--cc', default=shutil.which('cc') or shutil.which('clang'))
P.add_argument('--shader-tools', type=Path, action='append', default=[])
P.add_argument('--spv', type=Path, action='append', default=[])
A = P.parse_args()


def tool(*names):
    for name in names:
        for d in A.shader_tools:
            for suffix in ('', '.exe'):
                p = d / (name + suffix)
                if p.is_file():
                    return str(p)
        p = shutil.which(name)
        if p:
            return p
    P.error('missing ' + '/'.join(names))


if not A.cc:
    P.error('missing C compiler; pass --cc')
GLSL, VAL = tool('glslangValidator', 'glslc'), tool('spirv-val')

SHUFFLE = {345: 'Shuffle', 346: 'ShuffleXor', 347: 'ShuffleUp', 348: 'ShuffleDown'}
OP_SELECT, OP_AND, OP_BITEXTRACT, OP_BITCAST = 169, 167, 341, 124
OP_FUNCTION, OP_FUNCTION_END, OP_LABEL, OP_SEL_MERGE, OP_LOOP_MERGE, OP_ENTRY = 54, 56, 248, 247, 246, 15
EXITS = {253, 254, 252, 4416, 255}   # Return, ReturnValue, Kill, TerminateInvocation, Unreachable
OP_DEMOTE = 5380


def words(b):
    return struct.unpack('<%dI' % (len(b) // 4), b)


def audit(b):
    """(unguarded divergent shuffles, uniform shuffles) — same rules as the rewrite, written separately."""
    w = words(b)
    defs, types, entry, in_fn, p = {}, set(), None, False, 5
    while p < len(w):
        wc, op = w[p] >> 16, w[p] & 0xffff
        if op == OP_ENTRY:
            entry = w[p + 2]
        if 19 <= op <= 39:
            types.add(w[p + 1])
        in_fn = in_fn or op == OP_FUNCTION
        if in_fn and wc >= 3 and w[p + 1] in types:   # instructions with a result type
            defs[w[p + 2]] = (op, w[p:p + wc])
        p += wc

    def guarded(x):
        op, ins = defs.get(x, (0, ()))
        if op == OP_BITCAST:
            return guarded(ins[3])
        if op != OP_SELECT:
            return False
        cop, cins = defs.get(ins[3], (0, ()))
        return cop == OP_AND and defs.get(cins[4], (0,))[0] == OP_BITEXTRACT

    bad = uni = 0
    stack, in_fn, is_entry, gone, p = [], False, False, False, 5
    while p < len(w):
        wc, op = w[p] >> 16, w[p] & 0xffff
        if op == OP_FUNCTION:
            in_fn, is_entry, stack, gone = True, w[p + 2] == entry, [], False
        elif op == OP_FUNCTION_END:
            in_fn = False
        elif in_fn and op in (OP_SEL_MERGE, OP_LOOP_MERGE):
            stack.append(w[p + 1])
        elif in_fn and op == OP_LABEL:
            while stack and stack[-1] == w[p + 1]:
                stack.pop()
        elif in_fn and ((stack and op in EXITS) or op == OP_DEMOTE):
            gone = True
        elif in_fn and op in SHUFFLE:
            if not is_entry or stack or gone:
                bad += not guarded(w[p + 5])
            else:
                uni += 1
        p += wc
    return bad, uni


HEAD = '''#version 450
#extension GL_KHR_shader_subgroup_shuffle : require
#extension GL_KHR_shader_subgroup_shuffle_relative : require
layout(local_size_x=64) in;
layout(std430, binding=0) buffer F { float f[]; } bf;
layout(std430, binding=1) buffer D { uint d[]; } bd;
'''
# name: (unguarded before, uniform, guarded by the rewrite, skipped, body)  — counted by hand from the source
CASES = {
    # The device shape: per-thread "active count" bound, then shuffles under a data-dependent branch.
    'bound_then_branch': (2, 0, 2, 0, '''void main(){ uint i = gl_LocalInvocationID.x; float v = bf.f[i];
  if (i < bd.d[0]) { if (v > 0.5) { v = subgroupShuffle(v, i ^ 1u) + subgroupShuffle(v, 0u); } }
  bf.f[i] = v; }'''),
    # All four forms inside one branch; Up / Down / Xor take their source from the lane id.
    'four_forms_in_if': (4, 0, 4, 0, '''void main(){ uint i = gl_LocalInvocationID.x; float v = bf.f[i];
  if (bd.d[i] != 0u) { v += subgroupShuffle(v, 3u) + subgroupShuffleXor(v, 1u) + subgroupShuffleUp(v, 2u) + subgroupShuffleDown(v, 2u); }
  bf.f[i] = v; }'''),
    # Inside a loop whose trip count is per-thread.
    'in_loop': (1, 0, 1, 0, '''void main(){ uint i = gl_LocalInvocationID.x; float v = bf.f[i];
  for (uint k = 0u; k < bd.d[i]; k++) v = subgroupShuffle(v, k);
  bf.f[i] = v; }'''),
    # Top level, but after some lanes returned.
    'after_early_return': (1, 0, 1, 0, '''void main(){ uint i = gl_LocalInvocationID.x; float v = bf.f[i];
  if (bd.d[i] == 0u) return;
  bf.f[i] = subgroupShuffle(v, 0u); }'''),
    # Mixed: one uniform (left alone), one divergent (guarded).
    'mixed': (1, 1, 1, 0, '''void main(){ uint i = gl_LocalInvocationID.x; float v = subgroupShuffle(bf.f[i], 5u);
  if (v > 1.0) v = subgroupShuffle(v, i + 1u);
  bf.f[i] = v; }'''),
    # Negative controls: unchanged bytes.
    'uniform_only': (0, 2, 0, 0, '''void main(){ uint i = gl_LocalInvocationID.x;
  bf.f[i] = subgroupShuffle(bf.f[i], 7u) + subgroupShuffleXor(bf.f[i], 2u); }'''),
    'no_shuffle': (0, 0, 0, 0, '''void main(){ uint i = gl_LocalInvocationID.x;
  if (bd.d[i] != 0u) bf.f[i] = 1.0; }'''),
    # Vector result: not handled (Select on a vector needs a vector condition before SPIR-V 1.4) — counted, left as is.
    'vector_result': (1, 0, 0, 1, '''void main(){ uint i = gl_LocalInvocationID.x; vec2 v = vec2(bf.f[i]);
  if (bd.d[i] != 0u) v = subgroupShuffle(v, 1u);
  bf.f[i] = v.x + v.y; }'''),
}
HELPER = r'''
#include <stdio.h>
#include "nvn_vk_shuffle_guard.h"
#include "nvn_vk_subgroup64.h"
int main(int argc, char **argv) {
    if (argc != 4) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 3;
    fseek(f, 0, SEEK_END); long z = ftell(f); rewind(f);
    if (z < 0 || z % 4) return 4;
    uint32_t *w = malloc((size_t)z + 4), *copy = malloc((size_t)z + 4);
    if (!w || !copy || fread(w, 1, (size_t)z, f) != (size_t)z) return 4;
    fclose(f);
    memcpy(copy, w, (size_t)z);
    uint32_t nw = (uint32_t)(z / 4), n = 0; unsigned g = 0, u = 0, s = 0;
    uint32_t *o = NULL;
    int r = nvn_vk_shuffle_guard(w, nw, &o, &n, &g, &u, &s);
    if (memcmp(w, copy, (size_t)z)) return 5;
    if (r != 1 && (o || n != nw)) return 6;
    f = fopen(argv[2], "wb");
    if (!f) return 7;
    fwrite(o ? o : w, 4, o ? n : nw, f);
    fclose(f);
    uint32_t *l = NULL, ln = 0;   // the device path: 64-lane lowering runs on the guarded module
    int lr = nvn_vk_subgroup64(o ? o : w, o ? n : nw, 0xff, &l, &ln);
    f = fopen(argv[3], "wb");
    if (!f) return 7;
    fwrite(l ? l : (o ? o : w), 4, l ? ln : (o ? n : nw), f);
    fclose(f);
    printf("%d %u %u %u %d\n", r, g, u, s, lr);
    free(l); free(o); free(copy); free(w);
    return 0;
}
'''
fails = 0
with tempfile.TemporaryDirectory(prefix='s2a-shuffle-guard-') as tmp:
    d = Path(tmp)
    (d / 'check.c').write_text(HELPER)
    exe = d / 'check.exe'
    subprocess.run([A.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                    '-I' + str(ROOT / 'android/native/nvn'), str(d / 'check.c'), '-o', str(exe)], check=True)

    def run(spv, out, low):
        r = subprocess.run([exe, spv, out, low], check=True, capture_output=True, text=True, encoding='utf-8')
        return tuple(int(x) for x in r.stdout.split())

    neg = False
    for name, (want_bad, want_uni, want_g, want_s, body) in CASES.items():
        if not want_g and not neg:
            print('【负对照开始】（以下模块按设计不改写，保持原字节）'); neg = True
        src, spv, out, low = d / (name + '.comp'), d / (name + '.spv'), d / (name + '.out.spv'), d / (name + '.low.spv')
        src.write_text(HEAD + body + '\n')
        cmd = [GLSL, '-V', '--target-env', 'vulkan1.1', str(src), '-o', str(spv)] if 'glslang' in GLSL.lower() \
            else [GLSL, '--target-env=vulkan1.1', str(src), '-o', str(spv)]
        subprocess.run(cmd, check=True, capture_output=True)
        before = audit(spv.read_bytes())
        r, g, u, s, lr = run(spv, out, low)
        subprocess.run([VAL, '--target-env', 'vulkan1.1', str(out)], check=True)
        subprocess.run([VAL, '--target-env', 'vulkan1.1', str(low)], check=True)
        after = audit(out.read_bytes())
        ok = before == (want_bad, want_uni) and (g, u, s) == (want_g + want_s, want_uni, want_s) and lr >= 0
        ok = ok and (after == (want_s, want_uni) if want_g else out.read_bytes() == spv.read_bytes())
        print(f"{'ok  ' if ok else 'FAIL'} {name}: unguarded/uniform {before} -> {after}, guarded {g - s}, skipped {s}, 64-lane lowering {lr}")
        fails += not ok
    if neg:
        print('【负对照结束】')
    for spv in A.spv:
        out, low = d / (spv.stem + '.out.spv'), d / (spv.stem + '.low.spv')
        before = audit(spv.read_bytes())
        r, g, u, s, lr = run(spv, out, low)
        subprocess.run([VAL, '--target-env', 'vulkan1.1', str(out)], check=True)
        subprocess.run([VAL, '--target-env', 'vulkan1.1', str(low)], check=True)
        after = audit(out.read_bytes())
        ok = after[0] == s
        print(f"{'ok  ' if ok else 'FAIL'} {spv.name}: unguarded/uniform {before} -> {after}, guarded {g - s}, skipped {s}, 64-lane lowering {lr}")
        fails += not ok
    for name, ws in [('short', [0x07230203]),
                     ('zero-length', [0x07230203, 0x10000, 0, 10, 0, 0]),
                     ('truncated', [0x07230203, 0x10000, 0, 10, 0, 9 << 16 | 25])]:
        src, dst, low = d / (name + '.spv'), d / (name + '.out'), d / (name + '.low')
        src.write_bytes(struct.pack('<' + 'I' * len(ws), *ws))
        r = run(src, dst, low)
        assert r[0] == -1 and src.read_bytes() == dst.read_bytes(), name
    print(f"{len(CASES)} GLSL cases + {len(A.spv)} extra modules + 3 bounds cases; failures {fails}; GPU not exercised")
raise SystemExit(1 if fails else 0)
