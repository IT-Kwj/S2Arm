#!/usr/bin/env python3
"""rp_split.c 切 chunk 规划器的点变异负对照：每个变异体撤掉一处判据，t_rp_split 必须红在指定标记上。
源码树不动：变异体复制到 build/ 下重编。未变异本体必须全绿（退出 0）。
用法：python3 graphics/nvn/tests/rp_split_mutation_test.py（仓库根或任意 cwd，路径自 repo 根解析）"""
import os
import pathlib
import shutil
import subprocess
import sys
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[3] / 'tools'))
import cc_cache  # noqa: E402

REPO = pathlib.Path(__file__).resolve().parents[3]
SRC = REPO / 'graphics/nvn/replay/rp_split.c'
HDR = REPO / 'graphics/nvn/replay/rp_split.h'
TEST = REPO / 'graphics/nvn/tests/t_rp_split.c'
OBJ = REPO / 'graphics/nvn/gfx/nvn/nvn_obj.h'

MUTANTS = [
    ('切线不留后面每块下限', 'b[bi].pass_cum > cap', 'b[bi].pass_cum > cap + total_passes', 'RED T12-min-tail'),
    ('K 不按通道下限算', 'unsigned K = total_passes / min_passes;', 'unsigned K = max_chunks;', 'RED T9-kcalc'),
    ('max_chunks 钳到绝对上限而非请求值', 'if (K > max_chunks) K = max_chunks;', 'if (K > max_chunks) K = RP_SPLIT_MAX_CHUNKS;', 'RED T4-max'),
    ('均分目标偏移（切线不齐）', 'const unsigned want = j * target;', 'const unsigned want = j * (target + 1);', 'RED T1-shape'),
]


def build(work: pathlib.Path, source: pathlib.Path, out: pathlib.Path) -> int:
    cmd = ['cc', '-std=c11', '-D_DEFAULT_SOURCE', '-Wall', '-Wextra', '-Werror',
           '-I', str(REPO), '-I', str(OBJ.parent), '-I', str(OBJ.parent / 'include'), '-I', str(HDR.parent),
           '-o', str(out), str(TEST), str(source)]
    return cc_cache.run(cmd, cwd=work, capture_output=True, text=True).returncode   # 不变的源文件本进程内只编一次（tools/cc_cache.py）


def main() -> int:
    fails = []
    with cc_cache.fixed_src_dir('rp_split_mut') as td:
        work = pathlib.Path(td)
        base = work / 'rp_split_base.c'
        shutil.copy(SRC, base)
        bin_base = work / 't_base'
        if build(work, base, bin_base) != 0:
            print('RED 本体编译失败')
            return 1
        r = subprocess.run([str(bin_base)], capture_output=True, text=True)
        if r.returncode != 0 or '0 项红' not in r.stdout:
            print('RED 本体未全绿：', r.stdout.strip()[-200:])
            return 1
        print('本体全绿：', r.stdout.strip().splitlines()[-1])
        print('【负对照开始】')
        for i, (why, old, new, expect) in enumerate(MUTANTS):
            mut = work / f'rp_split_mut{i}.c'
            text = SRC.read_text(encoding='utf-8')
            if text.count(old) != 1:
                fails.append(f'{why}：变异锚点不唯一或缺失（{old!r} 出现 {text.count(old)} 次）')
                continue
            mut.write_text(text.replace(old, new), encoding='utf-8')
            bin_mut = work / f't_mut{i}'
            if build(work, mut, bin_mut) != 0:
                fails.append(f'{why}：变异体编译失败（编译失败不算有效的红）')
                continue
            r = subprocess.run([str(bin_mut)], capture_output=True, text=True)
            if r.returncode == 0 or expect not in r.stdout:
                fails.append(f'{why}：期望 {expect}，实得退出 {r.returncode} / 输出 {r.stdout.strip()[-160:]}')
            else:
                print(f'变异{i} 红在 {expect}（{why}）')
    if fails:
        for f in fails:
            print('RED', f)
        return 1
    print('【负对照结束】')
    print(f'rp_split_mutation：{len(MUTANTS)} 个变异体全部红在指定断言')
    return 0


if __name__ == '__main__':
    sys.exit(main())
