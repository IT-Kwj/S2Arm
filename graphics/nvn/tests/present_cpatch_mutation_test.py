#!/usr/bin/env python3
"""安卓上屏接社区满屏补丁画幅（rp_present.c 调 s2a_cpatch_present_aspect，同 Metal 上屏 present_blit）：t_nvn_replay 的 t_present_cpatch_aspect 正跑全绿；
负对照把接线撤掉（画幅恒当 0），补丁开着时仍按 16:9 等比贴合、左右各 228 黑边，单测必须红在「补丁画幅 2.2 → 0,0 2376x1080」那一行。"""
import os
from pathlib import Path
import subprocess
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools'))
import cc_cache  # noqa: E402
ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / 'build/present-cpatch-mutations'
OUT.mkdir(parents=True, exist_ok=True)
TARGET = 'graphics/nvn/replay/rp_present.c'
source = (ROOT / TARGET).read_text()
ANCHOR = 'const double ca = s2a_cpatch_present_aspect ? s2a_cpatch_present_aspect() : 0;'
sources = ['graphics/nvn/tests/t_nvn_replay.c', 'graphics/nvn/tests/nvn_clear_view_unused.c',
           *('graphics/nvn/replay/' + x for x in ('rp_exec.c', 'rp_split.c', 'rp_copy_t2b.c', 'rp_clear_tex.c', 'rp_draw_tex.c', 'rp_state.c', 'rp_entry.c', 'rp_res.c', 'rp_draw.c', 'rp_pass.c', 'rp_buf.c', 'nvn_unimpl.c')),
           'graphics/nvn/gfx/nvn/nvn_tex.c', 'graphics/nvn/gfx/tex/nvn_deswizzle.c']
base = [os.environ.get('CC', 'cc'), '-O2', '-g', '-DS2A_GPU_LAND_TEST', '-pthread', '-Wall', '-Wextra', '-Wno-unused-parameter', '-std=c11', '-D_DEFAULT_SOURCE', '-Werror',
        *('-I' + str(ROOT / x) for x in ('.', 'graphics/nvn/gfx/nvn', 'graphics/nvn/gfx/nvn/include', 'graphics/nvn/gfx/tex', 'graphics/nvn/replay'))]
if sys.platform == 'darwin':   # 回放核心对平台 / 后端可选件的弱引用：清单按源码弱声明推出（tools/weak_link_decl.py flags replay）
    base += subprocess.run([sys.executable, str(ROOT / 'tools/weak_link_decl.py'), 'flags', 'replay'], check=True, capture_output=True, text=True).stdout.split()


def run(name, code):
    path = OUT / (name + '.c'); path.write_text(code)
    exe = OUT / name
    cc_cache.run(base + [str(ROOT / x) for x in sources] + [str(path), '-lm', '-o', str(exe)], check=True, cwd=ROOT)
    return subprocess.run([str(exe), str(ROOT / 'docs/直连_Vulkan回放接线表.tsv')], capture_output=True, text=True, cwd=ROOT)


want_ok = 'cpatch present aspect 2.2: dst=0,0 2376x1080 expected 0,0 2376x1080'
pos = run('positive', source)
if pos.returncode or want_ok not in pos.stdout:
    raise SystemExit('【红】正跑没过：' + pos.stdout[-2000:] + pos.stderr)
print('正跑：' + want_ok, flush=True)
if source.count(ANCHOR) != 1:
    raise SystemExit('【红】负对照锚点不唯一 / 已挪动：' + ANCHOR)
print('【负对照开始】', flush=True)
r = run('not-wired', source.replace(ANCHOR, 'const double ca = 0;'))
want_bad = 'cpatch present aspect 2.2: dst=228,0 1920x1080 expected 0,0 2376x1080'
ok = r.returncode != 0 and want_bad in r.stdout
print(('负对照按设计红：' if ok else '负对照没红：') + (want_bad if ok else r.stdout[-1500:]), flush=True)
print('【负对照结束】', flush=True)
if not ok:
    raise SystemExit('【红】撤掉补丁画幅接线后单测没红在期望那一行')
print('PASS: 上屏补丁画幅接线 正跑 1 + 负对照 1（撤接线即红）')
