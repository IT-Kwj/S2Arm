#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁间接：tests/android_vk_extra_test.sh 调它（Linux 原生 lavapipe + Khronos validation；缺环境时调用方退 75）；入队预检会按改动单独挑本文件直接跑，所以本文件自己缺环境也退 75
"""Run the original SPIR-V image-size fixture with lavapipe and Vulkan validation."""
import os
import platform
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'android/core-link'))
import link_symbols
import host_link


def unready(what):
    # 缺环境按项目惯例退 75（环境未就绪，不判红）：列车路由会单独挑本文件直接跑，不一定经 tests/android_vk_extra_test.sh 的环境检查
    print(f'环境未就绪：缺 {what}')
    sys.exit(75)


def main():
    if platform.system() != 'Linux':
        unready(f'Linux 宿主（本机 {platform.system()}）')
    ndk = link_symbols.find_ndk()
    if not ndk:
        unready('固定 NDK 29 的 Vulkan 头')
    # Same lookup order as android/tests/vk/run.sh (find_layer / find_icd): explicit env, then ~/.local, then /usr.
    home = Path.home() / '.local/share/vulkan'
    layers = next((d for d in ([Path(os.environ['S2A_VK_LAYER_DIR'])] if os.environ.get('S2A_VK_LAYER_DIR') else
                               [home / 'explicit_layer.d', Path('/usr/share/vulkan/explicit_layer.d')])
                   if (d / 'VkLayer_khronos_validation.json').is_file()), None)
    if layers is None:
        unready('Khronos validation 层')
    icd = next((f for f in ([Path(os.environ['S2A_LAVAPIPE_ICD'])] if os.environ.get('S2A_LAVAPIPE_ICD') else
                            [home / 'icd.d/lvp_icd.json', *sorted(home.glob('icd.d/lvp_icd.*.json')),
                             Path('/usr/share/vulkan/icd.d/lvp_icd.json'), *sorted(Path('/usr/share/vulkan/icd.d').glob('lvp_icd.*.json'))])
                if f.is_file()), None)
    if icd is None:
        unready('lavapipe ICD')
    with tempfile.TemporaryDirectory(prefix='s2a-image-query-') as tmp:
        out = Path(tmp)
        for name in ('vulkan', 'vk_video'):
            (out / name).symlink_to(ndk / 'toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include' / name)
        inc = [out, *(ROOT / p for p in ('graphics/nvn/gfx/nvn', 'graphics/nvn/gfx/nvn/include',
               'graphics/nvn/gfx/tex', 'graphics/nvn/replay', 'android/native', 'android/native/nvn', 'android/native/direct', 'android/native/gfx_plat', 'runtime/include'))]
        sources = ('android/tests/vk/t_compute_image_query.c', 'android/native/nvn/backend_vulkan.c',
                   'graphics/nvn/replay/rp_res.c', 'graphics/nvn/replay/nvn_unimpl.c', 'graphics/nvn/gfx/tex/nvn_deswizzle.c', 'graphics/nvn/gfx/nvn/nvn_tex.c',
                   'android/native/direct/vk_device.c', 'android/native/direct/gs_path.c',
                   'android/native/capprobe/capprobe_host.c', 'android/native/nvn/nvn_vk_format.c',
                   'graphics/nvn/gfx/nvn/nvn_fmt_expand.c', 'android/native/nvn/nvn_vk_bcdec.c',
                   'android/native/nvn/nvn_vk_driver_cache.c', 'runtime/src/s2a_sha256.c',
                   'android/native/nvn/nvn_vk_program_result.c', 'android/native/direct/jv.c', 'android/native/direct/json.c')
        cmd = [os.environ.get('CC', 'cc'), '-std=c11', '-O1', '-D_POSIX_C_SOURCE=200809L',
               '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-ffunction-sections',
               '-fdata-sections', '-DS2A_ANDROID_VK_BACKEND_NVN_VK=1', *('-I' + str(p) for p in inc),
               *(str(ROOT / p) for p in sources), '-Wl,--gc-sections', '-lvulkan', '-lpthread', '-lm', '-o', str(out / 'test')]
        host_link.run(cmd, check=True, timeout=120)
        env = dict(os.environ, VK_DRIVER_FILES=str(icd), VK_ICD_FILENAMES=str(icd),
                   VK_LAYER_PATH=str(layers), VK_INSTANCE_LAYERS='VK_LAYER_KHRONOS_validation')
        result = subprocess.run([str(out / 'test')], env=env, capture_output=True, text=True, timeout=60)
        print(result.stdout, end=''); print(result.stderr, end='', file=sys.stderr)
        if result.returncode or 'Validation Error' in result.stderr:
            raise RuntimeError('GPU readback or Vulkan validation failed')
        print('【负对照开始】', flush=True)
        negative = subprocess.run([str(out / 'test')], env=dict(env, S2A_IMAGE_QUERY_WRONG_VIEW='1'),
                                  capture_output=True, text=True, timeout=60)
        if not negative.returncode or 'actual == width' not in negative.stderr or 'Validation Error' in negative.stderr:
            raise RuntimeError(f'wrong-view negative control failed: {negative.stderr}')
        print('【负对照结束】', flush=True)
        print('PASS: wrong view failed the width assertion')


if __name__ == '__main__':
    main()
