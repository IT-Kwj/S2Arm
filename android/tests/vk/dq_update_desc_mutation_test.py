#!/usr/bin/env python3
# 门禁手动：需要 Vulkan 容器（android/tests/vk/run.sh --land-readback，DQ=1）
"""DQ 描述符更新（nvn_vk_dq.inc w_vkUpdateDescriptorSets）的负对照：
把更新吞掉后，DQ=1 的 land-readback 必须在 VVL / 像素上红；跑完一定还原源码。
用法：python3 android/tests/vk/dq_update_desc_mutation_test.py
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
INC = ROOT / 'android/native/nvn/nvn_vk_dq.inc'
RUN = ROOT / 'android/tests/vk/run.sh'
ANCHOR = '''    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (!nwrite || ncopy || !wr) goto direct;'''
MUT = '''    VkCommandBuffer cb = VK_NULL_HANDLE;
    (void)dev; (void)nwrite; (void)wr; (void)ncopy; (void)cp; return;   // 变异：吞掉描述符更新
    if (!nwrite || ncopy || !wr) goto direct;'''


def run():
    return subprocess.run(['bash', str(RUN), '--land-readback'], cwd=ROOT, capture_output=True, text=True,
                          timeout=300, env={**__import__('os').environ, 'S2A_TEST_NVK_DQ': '1'})


def main():
    src = INC.read_text(encoding='utf-8')
    try:
        pos = run()
        if pos.returncode != 0 or 'LAND_READBACK valid and invalidated paths: failures=0' not in (pos.stdout + pos.stderr):
            sys.exit('正对照没过\n' + (pos.stdout + pos.stderr)[-1200:])
        print('正对照：绿', flush=True)
        print('【负对照开始】', flush=True)
        assert src.count(ANCHOR) == 1, '变异锚点必须恰好出现一次'
        INC.write_text(src.replace(ANCHOR, MUT), encoding='utf-8')
        try:
            r = run()
        finally:
            INC.write_text(src, encoding='utf-8')
        out = r.stdout + r.stderr
        if r.returncode == 0:
            sys.exit('吞掉描述符更新：变异体居然通过了')
        if 'LAND_READBACK valid and invalidated paths: failures=0' in out:
            sys.exit('吞掉描述符更新：红了但 land-readback 仍报 0')
        print('  吞掉描述符更新：已拦住（land-readback / VVL 红）', flush=True)
        print('【负对照结束】', flush=True)
    finally:
        INC.write_text(src, encoding='utf-8')
    print('PASS: DQ 描述符更新共 1 个变异体被单测拦住')


main()
