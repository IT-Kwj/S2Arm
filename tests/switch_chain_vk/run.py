#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""Same-value compare chain -> switch (StructuredIr/SwitchFormation.cs) on Vulkan: the Maxwell lookup chains of
tests/ampere_isa/cases.py ("switch 查表链") go through the production translator to SPIR-V on every run (the
shader_cases translator build, tests/shader_cases/run.py build), then android/tests/pipeprobe/pixprobe.c draws one
pixel per case on lavapipe and reads 4 uint32 back.
Checks, per chain:
  shape   spirv-val passes; exactly one OpSwitch with as many literal cases as distinct keys after the chain head
          (the head stays outside the switch); a translator that stops forming the switch goes red here.
  pixels  every case bit-exact against the expectation in cases.py, worked out by lookup semantics (first key equal
          to x gives its value, none gives the defaults) without running the translator.
  judge   negative control: the first chain's SPIR-V run with the second chain's cases must mismatch somewhere.
Exit 0 only when all three hold for every chain."""
import importlib.util, os, re, subprocess, sys, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent; ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / 'tests/shader_cases'))
import run as sc   # noqa: E402  shader_cases: translator build (cached by input digest), tool lookup, command timeouts


def load_cases():
    spec = importlib.util.spec_from_file_location('ampere_cases', ROOT / 'tests/ampere_isa/cases.py')
    m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    chains = {}
    for name, _new, inputs, body, want, _why, _tex in m.CASES:
        if not name.startswith('switch 查表链 '): continue
        tag = name[len('switch 查表链 '):name.rindex(' x=')]
        stage, code, _ctl = body
        assert stage == 'ps' and code[:0x30] == bytes(0x30), name   # NVN1 record header (zero) + SPH + code; the translator reads from the SPH
        c = chains.setdefault(tag, {'code': code[0x30:], 'keys': m.SW_KEYS[tag], 'cases': []})
        if c['code'] != code[0x30:]: raise SystemExit(f'【红】{tag}：同一条链的例子指令不同')
        c['cases'].append((name, inputs, want))
    if set(chains) != set(m.SW_KEYS): raise SystemExit(f'【红】cases.py 里的链 {sorted(chains)} 与 SW_KEYS {sorted(m.SW_KEYS)} 对不上')
    return chains


def pixels(probe, spv, cases, temp):
    txt = temp / 'cases.txt'
    txt.write_text(''.join(f"{i} {' '.join(map(str, inp))}\n" for i, (_n, inp, _w) in enumerate(cases)))
    r = subprocess.run([str(probe), str(spv), str(txt)], capture_output=True, text=True, timeout=120)
    if r.returncode: raise SystemExit(f'【红】pixprobe 退出 {r.returncode}：{r.stderr.strip()[-400:]}')
    lines = r.stdout.splitlines(); dev = lines[0]
    got = {int(p[0]): [int(x) for x in p[1:]] for p in (l.split() for l in lines[1:]) if len(p) == 5}
    return dev, [got.get(i) for i in range(len(cases))]


def main():
    chains = load_cases()
    with tempfile.TemporaryDirectory(prefix='switch-chain-vk-') as t:
        temp = Path(t)
        dll = sc.build(temp)
        manifest = []
        for i, (tag, c) in enumerate(chains.items()):
            b = temp / f'{i}.bin'; b.write_bytes(c['code'])
            c['spv'] = temp / f'{i}.spv'
            manifest.append({'id': f'switch/{i}', 'stage': 'fragment', 'binary': str(b), 'spirv': str(c['spv'])})
        (temp / 'manifest.json').write_text(__import__('json').dumps(manifest))
        env = {**os.environ, 'S2A_TEST_FADD32I_MUTATION': '0', 'S2A_TEST_IADD_PO_MUTATION': '0', sc.IADD_PO_CARRY_MUTATION: '0'}
        sc.command(['dotnet', dll, temp / 'manifest.json', temp / 'events.json'], env=env)
        probe = temp / 'pixprobe'
        sc.command([os.getenv('CC', 'cc'), '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'android/tests/pipeprobe'),
                    ROOT / 'android/tests/pipeprobe/pixprobe.c', '-Wl,-l:libvulkan.so.1', '-o', probe])
        val, dis = sc.tool('spirv-val'), sc.tool('spirv-dis')
        bad = 0; total = 0; dev = None
        for tag, c in chains.items():
            r = subprocess.run([val, '--target-env', 'vulkan1.1', str(c['spv'])], capture_output=True, text=True)
            if r.returncode: print(f'✗ {tag}：spirv-val 不过：{(r.stdout + r.stderr).strip()[-300:]}'); bad += 1
            asm = subprocess.run([dis, str(c['spv'])], capture_output=True, text=True, check=True).stdout
            sw = re.findall(r'OpSwitch %\w+ %\w+((?: -?\d+ %\w+)*)', asm)
            want_n = len(set(c['keys'][1:])); got_n = [len(re.findall(r' -?\d+ %', s)) for s in sw]
            ok = got_n == [want_n]
            print(f"{'✓' if ok else '✗'} {tag}：OpSwitch {len(sw)} 个、路数 {got_n}（应 1 个、{want_n} 路）"); bad += not ok
            dev, got = pixels(probe, c['spv'], c['cases'], temp)
            for (name, _inp, want), g in zip(c['cases'], got):
                total += 1
                if g != want: print(f'✗ {name}：读回 {g}，期望 {want}'); bad += 1
            print(f"  {tag}：{sum(g == w for (_n, _i, w), g in zip(c['cases'], got))}/{len(c['cases'])} 例逐位对")
        a, b = list(chains.values())[:2]
        print('【负对照开始】', flush=True)
        _d, cross = pixels(probe, a['spv'], b['cases'], temp)
        miss = sum(g != w for (_n, _i, w), g in zip(b['cases'], cross))
        print('【负对照结束】', flush=True)
        print(f"{'✓' if miss else '✗'} 负对照：第一条链的 SPIR-V 跑第二条链的 {len(b['cases'])} 例，{miss} 例与期望不同（判据必须判得出）"); bad += not miss
        print(f'{dev}；{len(chains)} 条链、{total} 例；{"全过" if not bad else f"{bad} 项红"}')
        return 1 if bad else 0


if __name__ == '__main__': sys.exit(main())
