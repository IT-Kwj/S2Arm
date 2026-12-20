#!/usr/bin/env python3
"""SHA-256 known answers and differential streaming tests for both capability paths."""
# 门禁间接：runtime/gate.sh 按组调用 native-test-sha256，由 runtime/tests/mk/sha256.mk 执行本脚本。
import ctypes
import hashlib
import os
from pathlib import Path
import platform
import random
import subprocess
import sys
import time
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import cc_cache  # noqa: E402  变异源文件固定目录（cc_cache.fixed_src_dir：编译缓存的键含源文件路径，临时目录次次不命中）

root = Path(__file__).resolve().parents[2]
out = root / 'build/runtime-sha256-test'
out.mkdir(parents=True, exist_ok=True)
cc = [os.environ.get('CC', 'cc'), '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-fPIC']
arm = platform.machine().lower() in ('aarch64', 'arm64') and sys.platform in ('darwin', 'linux')
vectors = [
    (b'', 'e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855'),
    (b'abc', 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'),
    (b'abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq',
     '248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1'),
    (b'a' * 1000000, 'cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0'),
]

with cc_cache.fixed_src_dir('sha256-test') as work:
    d = Path(work)
    obj = d / 'sha.o'
    interpose = ['-Dsysctlbyname=sha_test_sysctlbyname'] if sys.platform == 'darwin' else ['-Dgetauxval=sha_test_getauxval']
    source = root/'runtime/src/s2a_sha256.c'

    def build_modes(src, tag):
        subprocess.run([*cc, '-D_POSIX_C_SOURCE=200809L', *interpose, '-I'+str(source.parent), '-c', str(src), '-o', str(obj)], check=True)
        libs = []
        for mode in ('auto', 'scalar'):
            path = d / (tag + mode + '.so')
            subprocess.run([*cc, '-shared', str(obj), str(root/'runtime/tests/sha256_fixture.c'), '-o', str(path)], check=True)
            lib = ctypes.CDLL(str(path))
            lib.sha_test_digest.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_size_t, ctypes.c_uint, ctypes.c_void_p]
            lib.sha_test_digest.restype = None
            if mode == 'scalar':
                lib.sha_test_hide_sha2()
            libs.append(lib)
        return libs

    libs = build_modes(source, 'production-')

    def digest(lib, data, n, chunk, repeat=1):
        result = ctypes.create_string_buffer(32)
        lib.sha_test_digest(data, n, chunk, repeat, result)
        return result.raw

    for data, expected in vectors:
        for lib in libs:
            assert digest(lib, data, len(data), 101).hex() == expected, ('known answer', len(data))
    rng = random.Random(0x256)
    buf = bytes(rng.getrandbits(8) for _ in range(65536 + 16))
    backing = ctypes.create_string_buffer(buf)
    lengths = list(range(257)) + [65535, 65536] + [rng.randrange(65537) for _ in range(1024)]
    for i, n in enumerate(lengths):
        offset = i % 16
        addr = ctypes.byref(backing, offset)
        chunk = (1, 55, 63, 64, 65, 127, 4096, 65536)[i % 8]
        expected = hashlib.sha256(buf[offset:offset+n]).digest()
        assert digest(libs[0], addr, n, chunk) == digest(libs[1], addr, n, chunk) == expected, (i, n, chunk)
    print(f'PASS: 4 known answers and {len(lengths)} lengths, split updates, offsets 0..15', flush=True)

    if '--bench' in sys.argv:
        for size in (128, 4096, 65536):
            rounds = max(128, 2**23 // size)
            for k in (1, 0, 0, 1):
                start = time.perf_counter_ns()
                digest(libs[k], backing, size, size, rounds)
                elapsed = time.perf_counter_ns() - start
                print(f'{"scalar" if k else "auto"} {size} B: {elapsed/rounds:.1f} ns/hash')
    if arm:
        counts = [lib.sha_test_probes() for lib in libs]
        if counts != [1, 1]:
            sys.exit(f'FAIL: SHA2 capability lookup across calls: {counts}, expected [1, 1]')
        # Corrupt only the scalar compressor. With SHA2 the automatic arm must still
        # pass, whereas hiding the capability must now break the same known answer.
        text = source.read_text()
        anchor = 'ctx->h[0] += a;'
        assert text.count(anchor) == 1
        mutant = d/'mutant.c'
        mutant.write_text(text.replace(anchor, 'ctx->h[0] += a + 1;'))
        broken = build_modes(mutant, 'mutant-')
        expected = bytes.fromhex(vectors[1][1])
        results = [digest(lib, b'abc', 3, 3) == expected for lib in broken]
        print('【负对照开始】', flush=True)
        print(f'scalar mutation, automatic/hidden capability answers correct = {results}', flush=True)
        print('【负对照结束】', flush=True)
        assert results == [bool(libs[0].sha_test_hardware()), False], ('scalar mutation', results)
