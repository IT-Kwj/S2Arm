#!/usr/bin/env python3
"""宽画布：纹理构建器的尺寸入口都要按屏幕宽放大 1920 宽画布。

取出 hle_nvn.c 里真实的 TextureBuilder SetWidth / SetHeight / SetDepth / SetSize1D / SetSize2D /
SetSize3D / GetWidth 函数体，用最小纹理构建器替身编译运行。期望值手算：
宽屏开（屏幕宽 2608）时，1920 宽的 2D / 1D / 3D 画布经 SetSize2D / SetSize1D / SetSize3D /
SetWidth 都得到 2608，高 / 深不变；其他宽（1280、3840）与视频面 / 行距放不下的线性面按原规则还原。
宽屏关（0 / 1080 / 1920）时每个入口都原样返回输入（视频面还原规则由 t_wide_canvas ⑥ 与这里的 GetWidth 核）。
反证：把 nvnTextureBuilderSetSize2D 改回 TB(b)->d.width = w → ② 红。
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SOURCE = (ROOT / 'graphics/nvn/gfx/nvn/hle_nvn.c').read_text(encoding='utf-8')


def function(signature):
    start = SOURCE.index(signature)
    brace = SOURCE.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (SOURCE[end] == '{') - (SOURCE[end] == '}')
        end += 1
    return SOURCE[start:end]


PREAMBLE = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "nvn_wide.h"
typedef struct { nvn_texdesc d; } tex_builder_t;
#define TB(b) ((tex_builder_t *)(b))
#define NVN(name, ret, ...) ret name(__VA_ARGS__)
static int screen_w;
static int wide_w(void) { return nvn_wide_w(screen_w); }
'''

MAIN = r"""
static int checks, bad;
#define CHECK(c, ...) do { checks++; if (!(c)) { bad++; printf("FAIL "); printf(__VA_ARGS__); printf("\n"); } } while (0)
static tex_builder_t *reset(NVNtextureBuilder *b) { memset(b, 0, sizeof *b); return (tex_builder_t *)b; }
int main(void) {
    const int off[] = {0, 1080, 1920};
    for (unsigned i = 0; i < sizeof off / sizeof *off; i++) {   // ① 宽屏关：每个入口原样
        screen_w = off[i];
        NVNtextureBuilder raw; tex_builder_t *b = reset(&raw);
        nvnTextureBuilderSetSize2D(&raw, 1920, 1080);
        CHECK(b->d.width == 1920 && b->d.height == 1080 && b->d.depth == 1, "① 屏幕宽 %d SetSize2D=%ux%ux%u", off[i], b->d.width, b->d.height, b->d.depth);
        b = reset(&raw); nvnTextureBuilderSetSize3D(&raw, 1920, 1080, 7);
        CHECK(b->d.width == 1920 && b->d.height == 1080 && b->d.depth == 7, "① 屏幕宽 %d SetSize3D=%ux%ux%u", off[i], b->d.width, b->d.height, b->d.depth);
        b = reset(&raw); nvnTextureBuilderSetSize1D(&raw, 1920);
        CHECK(b->d.width == 1920 && b->d.height == 1 && b->d.depth == 1, "① 屏幕宽 %d SetSize1D=%ux%ux%u", off[i], b->d.width, b->d.height, b->d.depth);
        b = reset(&raw); nvnTextureBuilderSetWidth(&raw, 1920);
        CHECK(b->d.width == 1920, "① 屏幕宽 %d SetWidth=%u", off[i], b->d.width);
    }
    screen_w = 2608;   // ② 宽屏开：1920 画布各尺寸入口都放大；其他宽不变；查询读回放大后的宽
    NVNtextureBuilder raw; tex_builder_t *b = reset(&raw);
    nvnTextureBuilderSetSize2D(&raw, 1920, 1080);
    CHECK(b->d.width == 2608 && b->d.height == 1080 && b->d.depth == 1, "② SetSize2D=%ux%ux%u", b->d.width, b->d.height, b->d.depth);
    CHECK(nvnTextureBuilderGetWidth(&raw) == 2608, "② SetSize2D GetWidth=%d", nvnTextureBuilderGetWidth(&raw));
    b = reset(&raw); nvnTextureBuilderSetSize2D(&raw, 1280, 720);
    CHECK(b->d.width == 1280 && nvnTextureBuilderGetWidth(&raw) == 1280, "② 1280 被改宽 %u", b->d.width);
    b = reset(&raw); nvnTextureBuilderSetSize2D(&raw, 3840, 2160);
    CHECK(b->d.width == 3840, "② 3840 被改宽 %u", b->d.width);
    b = reset(&raw); nvnTextureBuilderSetSize3D(&raw, 1920, 1080, 7);
    CHECK(b->d.width == 2608 && b->d.height == 1080 && b->d.depth == 7, "② SetSize3D=%ux%ux%u", b->d.width, b->d.height, b->d.depth);
    b = reset(&raw); nvnTextureBuilderSetSize1D(&raw, 1920);
    CHECK(b->d.width == 2608 && b->d.height == 1 && b->d.depth == 1, "② SetSize1D=%ux%ux%u", b->d.width, b->d.height, b->d.depth);
    b = reset(&raw); nvnTextureBuilderSetWidth(&raw, 1920);
    CHECK(b->d.width == 2608, "② SetWidth=%u", b->d.width);
    b = reset(&raw); nvnTextureBuilderSetSize2D(&raw, 1920, 1080);
    b->d.format = NVN_FORMAT_R8;   // 视频面按原宽读回（存储宽在 Initialize 里还原，同 SetWidth 口径）
    CHECK(nvnTextureBuilderGetWidth(&raw) == 1920, "② R8 视频面 GetWidth 被放大 %d", nvnTextureBuilderGetWidth(&raw));
    b = reset(&raw); nvnTextureBuilderSetSize2D(&raw, 1920, 1080);
    b->d.format = NVN_FORMAT_RGBA8; b->d.flags = NVN_TEXTURE_FLAGS_LINEAR; b->d.stride = 7680;   // 行距放不下 2608x4 → 还原 1920；放得下则保留 2608
    CHECK(nvnTextureBuilderGetWidth(&raw) == 1920, "② 行距 7680 线性面 GetWidth=%d", nvnTextureBuilderGetWidth(&raw));
    b->d.stride = 10432;
    CHECK(nvnTextureBuilderGetWidth(&raw) == 2608, "② 行距 10432 线性面 GetWidth=%d", nvnTextureBuilderGetWidth(&raw));
    printf("%s t_nvn_wide_builder：%d 项，%d 项没过\n", bad ? "✗" : "✓", checks, bad);
    return bad != 0;
}
"""


def main():
    parts = [
        PREAMBLE,
        function('NVN(nvnTextureBuilderSetWidth,'),
        function('NVN(nvnTextureBuilderSetHeight,'),
        function('NVN(nvnTextureBuilderSetDepth,'),
        function('NVN(nvnTextureBuilderSetSize1D,'),
        function('NVN(nvnTextureBuilderSetSize2D,'),
        function('NVN(nvnTextureBuilderSetSize3D,'),
        function('NVN(nvnTextureBuilderGetWidth,'),
        MAIN,
    ]
    with tempfile.TemporaryDirectory(prefix='nvn-wide-builder-') as temp:
        source = Path(temp) / 'test.c'
        source.write_text('\n'.join(parts), encoding='utf-8')
        binary = Path(temp) / 'test'
        subprocess.run([
            os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
            '-I', str(ROOT / 'graphics/nvn/gfx/nvn'),
            '-I', str(ROOT / 'graphics/nvn/gfx/nvn/include'),
            str(source), str(ROOT / 'graphics/nvn/gfx/nvn/nvn_tex.c'), '-o', str(binary),
        ], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
