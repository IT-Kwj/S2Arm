#!/usr/bin/env python3
"""Real producer -> real Maxwell compiler -> result parser; synthetic inputs only."""
import base64
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'build/tbuf-real-red'
if OUT.exists():
    shutil.rmtree(OUT)
OUT.mkdir(parents=True)
sys.path.insert(0, str(Path(__file__).resolve().parent))
import dotnet_chain  # noqa: E402
SRC = OUT / 'maxwell'
SRC.mkdir()


def guest(fragment, ops, reads=()):
    blocks = (len(ops) + 3) // 3
    code = bytearray(0x50 + blocks * 32)
    struct.pack_into('<I', code, 0, (2 if fragment else 1) | (3 << 5) | ((5 if fragment else 1) << 10))
    if fragment:
        struct.pack_into('<I', code, 72, 15)
        for loc in reads: code[24 + loc] = 0xAA
    for i in range(blocks * 4):
        oi = (i // 4) * 3 + i % 4 - 1
        op = 0x001f8000fc0007e0 if i % 4 == 0 else ops[oi] if oi < len(ops) else 0xe30000000007000f
        struct.pack_into('<Q', code, 0x50 + i * 8, op)
    return code


def fadd(reg, value):
    bits = struct.unpack('<I', struct.pack('<f', value))[0]
    return 0x0800000000000000 | (bits << 20) | (7 << 16) | (0xff << 8) | reg


def ldc(reg, offset):
    return 0xef90000000000000 | (4 << 48) | (2 << 36) | (offset << 20) | (7 << 16) | (0xff << 8) | reg


def lop_or(dest, a, b):
    return 0x5c40000000000000 | (7 << 48) | (1 << 41) | (b << 20) | (7 << 16) | (a << 8) | dest


def tld_bindless_1d(dest, coord, handle):
    # InstTable TldB opcode 0xdd; InstTldB fields: dim=0 (1D), lod=0, RGBA mask.
    return 0xdd00000000000000 | (7 << 16) | (15 << 31) | (handle << 20) | (coord << 8) | dest


def ald_at(reg, loc):
    return 0xefd8000000000000 | (0xff << 39) | ((0x80 + loc * 16) << 20) | (7 << 16) | (0xff << 8) | reg


def emit(cut=False):
    return 0xfbe0000000000000 | ((3 if cut else 1) << 39) | (0xff << 20) | (7 << 16) | (0xff << 8) | 0xff


vs = guest(False, [])
fs = guest(True, [fadd(2, 0), ldc(6, 0x168), ldc(7, 0x568), lop_or(4, 6, 7), tld_bindless_1d(0, 2, 4)])
ald = 0xefd8000000000000 | (0xff << 39) | (0x80 << 20) | (7 << 16) | (0xff << 8)
ast = 0xeff0000000000000 | (0xff << 39) | (0x80 << 20) | (7 << 16) | (0xff << 8)
ast_pos = 0xeff0000000000000 | (0xff << 39) | (3 << 47) | (0x70 << 20) | (7 << 16) | (0xff << 8) | 4
gs = guest(False, [ald, ast, fadd(4, -1), fadd(5, -1), fadd(6, 0), fadd(7, 1), ast_pos, emit(),
                   fadd(4, 3), ast_pos, emit(), fadd(4, -1), fadd(5, 3), ast_pos, emit(True)])
struct.pack_into('<I', gs, 0, 1 | (3 << 5) | (4 << 10))
struct.pack_into('<III', gs, 8, 1 << 24, 7 << 24, 3)
# Bound TLD uses an immediate c2 word (8 = combined texture slot 0). This
# avoids adding an unrelated explicit c2 uniform read to the compute shader.
tld_bound_1d = 0xdc00000000000000 | (7 << 16) | (15 << 31) | (8 << 36) | (8 << 8) | 2
cs_ops = [0xef9500310007ff00, fadd(8, 0), tld_bound_1d,
          0xeedc200000070002, 0xe30000000007000f]
cs = bytearray(((len(cs_ops) + 2) // 3) * 32)
for i, op in enumerate(cs_ops):
    struct.pack_into('<Q', cs, (i // 3 * 4 + i % 3 + 1) * 8, op)
for name, code in [('vs', vs), ('fs', fs), ('gs', gs), ('cs', cs)]:
    (SRC / (name + '.bin')).write_bytes(code)

cli = ROOT / 'graphics/tools/direct/compiler/cli'
tests = ROOT / 'graphics/tools/direct/tests/compiler'
dotnet_chain.run(tests, ['--emit-caps', OUT/'caps'], OUT)
caps = json.loads((OUT/'caps/caps.json').read_text())
caps['features']['geometryShader'] = True
caps['features']['geometryShaderOcclusionQuery'] = True
(OUT/'caps-gs.json').write_text(json.dumps(caps, separators=(',', ':')))
dotnet_chain.run(cli, ['profile', '--caps', OUT/'caps-gs.json', '--output', OUT/'profile.json'], OUT)
identity = json.loads(dotnet_chain.run(cli, ['identity'], OUT, capture=True))
subprocess.run([sys.executable, str(ROOT/'android/tests/nvk_shader_pool_test.py'), '--emit-real-tbuf', str(OUT/'profile.json'),
                identity['translatorClosure'], str(SRC), str(OUT/'production.json')], check=True)
req = json.loads((OUT/'production.json').read_text())


def without_target_fact(request):
    copy = json.loads(json.dumps(request))
    copy['program']['textures'] = [t for t in copy['program']['textures']
                                    if not (t['stage'] == 'fs' and t['handle'] == 90 and t['cbufSlot'] == 2)]
    return copy


def compile_request(request, name):
    path = OUT / (name + '.json')
    path.write_text(json.dumps(request, separators=(',', ':')))
    return dotnet_chain.run_result(cli, ['compile', '--request', path, '--output', OUT/name], OUT)


fact = {'stage': 'fs', 'handle': 90, 'cbufSlot': 2, 'samplerType': 'buffer', 'format': 'R8G8B8A8Unorm',
        'isBuffer': True, 'normalized': False, 'separate': True, 'arrayLength': 1}
controls = []
control_bindings = []
for name, sampler, is_buffer in [('buffer-control', 'buffer', True), ('image-control', '1d', False)]:
    control = without_target_fact(req)
    item = dict(fact, samplerType=sampler, isBuffer=is_buffer)
    control['program']['textures'].append(item)
    result = compile_request(control, name)
    if result.returncode:
        print('SETUP FAILED:', name, result.stdout, result.stderr, file=sys.stderr)
        sys.exit(2)
    content = json.loads((OUT/name/'program.json').read_text())['content']
    bindings = [b for b in content['bindings'] if b['stage'] == 'fs' and b['kind'] == 'texture']
    expected = 'buffer-texture' if is_buffer else 'texture'
    if len(bindings) != 1 or bindings[0]['source'] != expected:
        print('SETUP FAILED: compiler did not emit the expected real', expected, 'binding:', bindings, file=sys.stderr)
        sys.exit(2)
    controls.append(OUT/name/'program.json')
    control_bindings.append(bindings[0])
    print('CONTROL PASS: real compiler emitted', expected, flush=True)

common = ('stage', 'kind', 'set', 'binding', 'slot', 'count', 'samp_slot')
if any(control_bindings[0].get(k) != control_bindings[1].get(k) for k in common):
    print('SETUP FAILED: buffer/image bindings use different coordinates', control_bindings, file=sys.stderr)
    sys.exit(2)

removed = compile_request(without_target_fact(req), 'without-fact')
if not removed.returncode or 'MISSING_FACT' not in removed.stderr or 'QuerySamplerType' not in removed.stderr:
    print('SETUP FAILED: removing the exact fact must trigger QuerySamplerType MISSING_FACT:', removed.stderr, file=sys.stderr)
    sys.exit(2)
print('NEGATIVE CONTROL PASS: remove exact fact -> QuerySamplerType MISSING_FACT', flush=True)

result = compile_request(req, 'production')
failed = 0
if result.returncode:
    print('FAIL: production BUFFER fact must reach real compiler:', result.stderr.strip(), flush=True)
    if 'MISSING_FACT' not in result.stderr or 'QuerySamplerType' not in result.stderr:
        print('SETUP FAILED: wrong compiler failure', file=sys.stderr)
        sys.exit(2)
    failed += 1
else:
    content = json.loads((OUT/'production/program.json').read_text())['content']
    bindings = [b for b in content['bindings'] if b['stage'] == 'fs' and b['kind'] == 'texture']
    if len(bindings) != 1 or bindings[0]['source'] != 'buffer-texture':
        print('FAIL: production BUFFER must compile as buffer-texture:', bindings, flush=True)
        failed += 1
    else:
        print('PASS: production BUFFER fact reaches real compiler', flush=True)

# 追不到槽的纹素缓冲句柄（TLD.B 句柄来自属性位置 1）：整池回退声明浮点类，不能拿伪句柄 0x40000000 / cbufSlot 0 去查贴图格式。
pool_req = json.loads(json.dumps(req))
for st in pool_req['program']['stages']:
    if st and st['stage'] == 'fs':
        st['code'] = base64.b64encode(guest(True, [ald_at(4, 1), fadd(2, 0), tld_bindless_1d(0, 2, 4)], [1])).decode()
        st['constantBufferUse'] = 0
pool_req['requestId'] = 'pool-tbuf'
pool_req['program']['textures'] = []
pool_res = compile_request(pool_req, 'pool-tbuf')
pool_result = OUT/'pool-tbuf'/'program.json'
if pool_res.returncode:
    print('FAIL: buffer texture pool request must compile without per-handle format fact:', pool_res.stderr, file=sys.stderr)
    failed += 1
else:
    pool_content = json.loads(pool_result.read_text())['content']
    pool_binds = [b for b in pool_content['bindings'] if b.get('pool')]
    tbuf = [b for b in pool_binds if b.get('pool') == 'buffer-texture']
    samp = [b for b in pool_binds if b.get('pool') == 'sampler']
    if len(tbuf) != 1 or tbuf[0]['source'] != 'buffer-texture' or len(samp) != 1:
        print('FAIL: buffer texture pool request must compile to buffer-texture pool + sampler pool:', pool_binds, file=sys.stderr)
        failed += 1
    else:
        print('PASS: real compiler emits float-class buffer texture pool array', flush=True)

# 非一致索引的纹素缓冲数组要声明 UniformTexelBufferArrayNonUniformIndexing（5311）：设备据此开特性（vk_device.c）、合规核对据此认
#   （spirv_compliance.h）；只声明 SampledImageArrayNonUniformIndexing（5307）时设备不开这一位、校验层也查不出。
#   上面的设备档没开描述符索引（生成器不标非一致）：这里另出一份四位全开的设备档，同一段整池纹素缓冲客体码再翻一遍
def spv_caps(b64):
    w = base64.b64decode(b64)
    words = [int.from_bytes(w[i:i+4], 'little') for i in range(0, len(w), 4)]
    found, i = set(), 5
    while i < len(words) and words[i] >> 16:
        if words[i] & 0xFFFF == 17:   # OpCapability
            found.add(words[i + 1])
        i += words[i] >> 16
    return found


def fs_caps(program_json):
    stages = json.loads(Path(program_json).read_text())['content']['stages']
    fs_stage = [st for st in stages if st and st.get('stage') == 'fs' and st.get('spirv')]
    return spv_caps(fs_stage[0]['spirv']) if fs_stage else None


if not pool_res.returncode:
    off = fs_caps(pool_result)
    if off is None or 5311 in off or 5307 in off:
        print('FAIL: profile without descriptor indexing must not declare non-uniform array capabilities:', off, file=sys.stderr)
        failed += 1
caps_di = json.loads(json.dumps(caps))
caps_di['descriptorIndexing'] = {k: True for k in ('enabled', 'runtimeArray', 'partiallyBound', 'sampledImageArrayNonUniformIndexing',
                                                   'storageImageArrayNonUniformIndexing', 'variableDescriptorCount', 'sampledImageUpdateAfterBind')}
(OUT/'caps-di.json').write_text(json.dumps(caps_di, separators=(',', ':')))
dotnet_chain.run(cli, ['profile', '--caps', OUT/'caps-di.json', '--output', OUT/'profile-di.json'], OUT)
subprocess.run([sys.executable, str(ROOT/'android/tests/nvk_shader_pool_test.py'), '--emit-real-tbuf', str(OUT/'profile-di.json'),
                identity['translatorClosure'], str(SRC), str(OUT/'production-di.json')], check=True)
pool_di = json.loads((OUT/'production-di.json').read_text())
pool_di['program']['stages'] = pool_req['program']['stages']
pool_di['program']['textures'] = []
pool_di['requestId'] = 'pool-tbuf-di'
di_res = compile_request(pool_di, 'pool-tbuf-di')
di = fs_caps(OUT/'pool-tbuf-di'/'program.json') if not di_res.returncode else None
if di is None or 5311 not in di or 5307 not in di:
    print('FAIL: buffer texture pool SPIR-V must declare UniformTexelBufferArrayNonUniformIndexing (5311) with 5307:',
          di_res.stderr.strip()[-300:] if di_res.returncode else sorted(di or ()), file=sys.stderr)
    failed += 1
else:
    print('PASS: buffer texture pool SPIR-V declares UniformTexelBufferArrayNonUniformIndexing (5311) only with descriptor indexing on', flush=True)

exe = OUT/'parse'
subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I'+str(ROOT/'android/native'),
                str(ROOT/'android/tests/tbuf_result_test.c'), str(ROOT/'android/native/nvn/nvn_vk_program_result.c'),
                str(ROOT/'android/native/direct/jv.c'), str(ROOT/'android/native/direct/json.c'), '-o', str(exe)], check=True)
same = subprocess.run([str(exe), str(controls[1]), str(controls[1])], text=True, capture_output=True)
if same.returncode != 1 or 'parser loses buffer-texture classification' not in same.stderr:
    print('SETUP FAILED: parser comparison negative control did not fail:', same.stderr, file=sys.stderr)
    sys.exit(2)
print('NEGATIVE CONTROL PASS: identical parsed binding is rejected by comparator', flush=True)
parsed = subprocess.run([str(exe), *(str(p) for p in controls)], text=True, capture_output=True)
sys.stdout.write(parsed.stdout)
sys.stderr.write(parsed.stderr)
if parsed.returncode == 2:
    sys.exit(2)
failed += parsed.returncode != 0
if pool_result.exists():
    for args in (['--pool', str(pool_result)],):
        result = subprocess.run([str(exe), *args], text=True, capture_output=True)
        sys.stdout.write(result.stdout); sys.stderr.write(result.stderr)
        failed += result.returncode != 0
    result = subprocess.run([sys.executable, str(ROOT/'android/tests/nvk_shader_pool_test.py'), '--tbuf-layout', str(pool_result), '--pool'])
    failed += result.returncode != 0
else:
    failed += 1
# A source that disagrees with proven SPIR-V does not reject the program: SPIR-V wins.
for source_index, lie, want_rc, want in [(0, 'texture', 0, 'remain distinguishable'), (1, 'buffer-texture', 1, 'parsed bindings are identical')]:
    data = json.loads(controls[source_index].read_text())
    binding = next(b for b in data['content']['bindings'] if b['stage'] == 'fs' and b['kind'] == 'texture')
    binding['source'] = lie
    path = OUT / ('false-source-' + lie + '.json')
    path.write_text(json.dumps(data, separators=(',', ':')))
    bad = subprocess.run([str(exe), str(path), str(controls[1])], text=True, capture_output=True)
    if bad.returncode != want_rc or want not in (bad.stdout + bad.stderr):
        print('FAIL: contradictory', lie, 'source must follow SPIR-V:', bad.stdout, bad.stderr, file=sys.stderr)
        failed += 1
    else:
        print('PASS: contradictory', lie, 'source follows SPIR-V')

data = json.loads(controls[0].read_text())
binding = next(b for b in data['content']['bindings'] if b['stage'] == 'fs' and b['kind'] == 'texture')
del binding['source']
no_source = OUT/'buffer-without-source.json'
no_source.write_text(json.dumps(data, separators=(',', ':')))
result = subprocess.run([str(exe), str(no_source), str(controls[1])], text=True, capture_output=True)
if result.returncode:
    print('FAIL: legacy result must classify buffer from SPIR-V:', result.stderr, file=sys.stderr)
    failed += 1
else:
    print('PASS: source-free result classifies buffer from SPIR-V')

data = json.loads(no_source.read_text())
next(s for s in data['content']['stages'] if s['stage'] == 'fs')['spirv'] = 'AwIjBwABAwAAAAAAAQAAAAAAAAA='
unproven = OUT/'buffer-unproven.json'
unproven.write_text(json.dumps(data, separators=(',', ':')))
result = subprocess.run([str(exe), str(unproven), str(controls[1])], text=True, capture_output=True)
if result.returncode != 1 or 'parsed bindings are identical' not in result.stderr:
    print('FAIL: source-free unproven descriptor must fall back to a plain texture:', result.stdout, result.stderr, file=sys.stderr)
    failed += 1
else:
    print('PASS: source-free unproven descriptor falls back to a plain texture')

for args in [('--tbuf-layout', str(controls[0])),
             ('--execute-tbuf', str(OUT/'profile.json'), identity['translatorClosure'], str(SRC), str(OUT/'production/program.json'))]:
    if args[0] == '--execute-tbuf' and not (OUT/'production/program.json').exists():
        continue
    result = subprocess.run([sys.executable, str(ROOT/'android/tests/nvk_shader_pool_test.py'), *args])
    failed += result.returncode != 0

subprocess.run([sys.executable, str(ROOT/'android/tests/nvk_shader_pool_test.py'), '--emit-compute-tbuf',
                str(OUT/'profile.json'), identity['translatorClosure'], str(SRC), str(OUT/'compute-production.json')], check=True)
compute = json.loads((OUT/'compute-production.json').read_text())
compute_facts = [t for t in compute['program']['textures'] if t['stage'] == 'cs' and t['handle'] == 8 and t['cbufSlot'] == -1]
if len(compute_facts) != 1 or compute_facts[0]['samplerType'] != 'buffer' or not compute_facts[0]['isBuffer']:
    print('FAIL: production compute request lacks BUFFER fact:', compute_facts, file=sys.stderr)
    failed += 1
else:
    print('PASS: production compute request contains BUFFER fact')
without = json.loads(json.dumps(compute))
without['program']['textures'] = [t for t in without['program']['textures']
                                  if not (t['stage'] == 'cs' and t['handle'] == 8 and t['cbufSlot'] == -1)]
negative = compile_request(without, 'compute-without-fact')
if not negative.returncode or 'MISSING_FACT' not in negative.stderr or 'QueryTextureIsBuffer' not in negative.stderr:
    print('SETUP FAILED: compute missing-fact control:', negative.stderr, file=sys.stderr)
    sys.exit(2)
print('NEGATIVE CONTROL PASS: compute without exact BUFFER fact -> QueryTextureIsBuffer MISSING_FACT')
compiled = compile_request(compute, 'compute-production')
if compiled.returncode:
    print('FAIL: production compute BUFFER compile:', compiled.stderr, file=sys.stderr)
    failed += 1
else:
    result_path = OUT/'compute-production/program.json'
    result_json = json.loads(result_path.read_text())
    binding = [b for b in result_json['content']['bindings'] if b['stage'] == 'cs' and b['kind'] == 'texture']
    if len(binding) != 1 or binding[0]['source'] != 'buffer-texture':
        print('FAIL: compute compiler output lacks buffer-texture:', binding, file=sys.stderr)
        failed += 1
    else:
        print('PASS: production compute BUFFER compiles to buffer-texture')
    for args in [('--tbuf-layout', str(result_path), '--compute'),
                 ('--execute-compute-tbuf', str(OUT/'profile.json'), identity['translatorClosure'], str(SRC), str(result_path))]:
        result = subprocess.run([sys.executable, str(ROOT/'android/tests/nvk_shader_pool_test.py'), *args])
        failed += result.returncode != 0
    result = subprocess.run([sys.executable, str(ROOT/'android/tests/nvk_shader_pool_test.py'), '--tbuf-withdraw',
                             str(OUT/'profile.json'), identity['translatorClosure'], str(SRC),
                             str(OUT/'production/program.json'), str(result_path)])
    failed += result.returncode != 0
    for stage, original in [('graphics', OUT/'production/program.json'), ('compute', result_path)]:
        data = json.loads(original.read_text())
        binding = next(b for b in data['content']['bindings'] if b['stage'] == ('fs' if stage == 'graphics' else 'cs') and b['kind'] == 'texture')
        binding.pop('slot', None); binding.pop('samp_slot', None)
        binding['uboHandle'] = {'slot': 1, 'offset': 16}
        modified = OUT/(stage + '-tbufu.json')
        modified.write_text(json.dumps(data, separators=(',', ':')))
        result = subprocess.run([sys.executable, str(ROOT/'android/tests/nvk_shader_pool_test.py'), '--reject-' + stage + '-tbufu',
                                 str(OUT/'profile.json'), identity['translatorClosure'], str(SRC), str(modified)])
        failed += result.returncode != 0
sys.exit(1 if failed else 0)
