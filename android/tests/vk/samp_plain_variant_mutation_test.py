#!/usr/bin/env python3
# 门禁间接：tests/android_vk_extra_test.sh 调它（变异体经 android/tests/vk/run.sh --sampler-minmax-only 跑；缺环境时调用方退 75）
"""samp_plain_variant 原子快路的负对照：撤掉快路后，同一采样器第二次绑定必须判红。"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
BACKEND = ROOT / 'android/native/nvn/backend_vulkan.c'
RUN = ROOT / 'android/tests/vk/run.sh'
OLD = '''    VkSampler fast = __atomic_load_n(&s->plain_sampler, __ATOMIC_ACQUIRE);
    if (fast) { __atomic_fetch_add(&g_plain_sampler_fast, 1, __ATOMIC_RELAXED); return fast; }'''
NEW = '''    VkSampler fast = __atomic_load_n(&s->plain_sampler, __ATOMIC_ACQUIRE);
    if (0) { __atomic_fetch_add(&g_plain_sampler_fast, 1, __ATOMIC_RELAXED); return fast; }'''


def main():
    src = BACKEND.read_text(encoding='utf-8')
    if src.count(OLD) != 1:
        sys.exit('快路变异锚点数量不对（%d）' % src.count(OLD))
    build = ROOT / 'build'
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='s2a-samp-neg-', dir=build) as td:
        variant = Path(td) / 'backend_vulkan.c'
        variant.write_text(src.replace(OLD, NEW), encoding='utf-8')
        env = {**os.environ, 'S2A_VK_BACKEND_SRC': str(variant.relative_to(ROOT))}
        r = subprocess.run(['bash', str(RUN), '--sampler-minmax-only'], cwd=ROOT,
                           capture_output=True, text=True, timeout=300, env=env)
    out = r.stdout + r.stderr
    print('【负对照开始】', flush=True)
    if r.returncode == 0:
        sys.exit('撤掉快路后变异体居然通过了')
    want = 'C976r 快路：第二次绑定应走原子快路'
    if want not in out:
        sys.exit('红了但不在预期断言（期望 %r）\n%s' % (want, out[-3000:]))
    print('【负对照结束】', flush=True)
    print('PASS: samp_plain_variant 快路变异被 C976r 拦住（红在「%s」）' % want)


main()
