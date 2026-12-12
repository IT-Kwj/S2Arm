#!/usr/bin/env python3
# 门禁间接：tests/android_vk_extra_test.sh 调它（变异体经 android/tests/vk/run.sh --fb-pool-only 跑；缺环境时调用方退 75）
"""反馈对象池的负对照。

只改临时源码副本（S2A_VK_BACKEND_SRC），不碰跟踪文件：
① 分配不再从空闲链取 → 第二轮又 calloc；
② 归还时直接 free、不进池 → 池里没有对象可复用。
用法：python3 android/tests/vk/feedback_pool_mutation_test.py
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
BACKEND = ROOT / 'android/native/nvn/backend_vulkan.c'
RUN = ROOT / 'android/tests/vk/run.sh'
MUTATIONS = [
    ('分配不复用',
     '''    pthread_mutex_lock(&g_fb_pool_mu);
    struct feedback_copy *f = g_fb_pool_free;
    if (f) { g_fb_pool_free = f->next; g_fb_pool_n--; g_fb_pool_reuse++; }
    pthread_mutex_unlock(&g_fb_pool_mu);''',
     '''    pthread_mutex_lock(&g_fb_pool_mu);
    struct feedback_copy *f = NULL;
    pthread_mutex_unlock(&g_fb_pool_mu);''',
     '反馈池：第二轮不应再 calloc'),
    ('归还直接 free',
     '        if (g_fb_pool_n < FB_POOL_MAX) { f->next = g_fb_pool_free; g_fb_pool_free = f; g_fb_pool_n++; }\n        else free(f);',
     '        free(f);',
     '反馈池：首轮归还后池里期望'),
]


def run_with(backend_src):
    env = {**os.environ, 'S2A_VK_BACKEND_SRC': str(backend_src)}
    return subprocess.run(['bash', str(RUN), '--fb-pool-only'], cwd=ROOT,
                          capture_output=True, text=True, timeout=300, env=env)


def main():
    src = BACKEND.read_text(encoding='utf-8')
    print('【负对照开始】', flush=True)
    for name, old, new, want in MUTATIONS:
        if src.count(old) != 1:
            sys.exit('%s：变异锚点数量不对（%d）' % (name, src.count(old)))
        build = ROOT / 'build'
        build.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='s2a-fbpool-neg-', dir=build) as td:
            variant = Path(td) / 'backend_vulkan.c'
            variant.write_text(src.replace(old, new), encoding='utf-8')
            r = run_with(variant.relative_to(ROOT))
        out = r.stdout + r.stderr
        if r.returncode == 0:
            sys.exit(name + '：变异体居然通过了')
        if want not in out:
            sys.exit('%s：红了但不在预期断言（期望 %r）\n%s' % (name, want, out[-3000:]))
        print('  %s：已拦住（红在「%s」）' % (name, want), flush=True)
    print('【负对照结束】', flush=True)
    print('PASS: 反馈对象池共 %d 个变异体被单测拦住' % len(MUTATIONS))


main()
