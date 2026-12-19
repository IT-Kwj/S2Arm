#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""pipeprobe 宿主端：从 .s2arm 抽离线库 SPIR-V 段、编真机探针、adb 推到手机逐段建管线、收 JSON 出表。

真机端是 android/tests/pipeprobe/pipeprobe.c：每段在子进程里读入口阶段、按需走产品同一份子组阶段改写
（android/native/nvn/nvn_vk_subgroup_stage.h）、按 SPIR-V 反射补管线布局、交真驱动建管线，一段一行 JSON。

子命令：
  extract <x.s2arm> <段目录> [--chain C] [--only-lowerable 掩码]
      从 zstd tar 里取 pack/shaders/direct/b-*-vk 离线库，按 lib.idx 拆出 kind 52（_b.spv）各段，
      写成 <段目录>/<16 位键>.spv；--only-lowerable 只留该掩码下会被改写（status 1）的段（本机编
      pipeprobe_host.c 调同一个头判）。
  reflect <段目录> <输出目录>
      本机跑真机同一份布局反射（pipeprobe_spv.h），报每阶段能建 / 跳过（含原因）；片元段生成的配对
      顶点着色器写成 <输出目录>/<键>.vs.spv 并逐个过 spirv-val --target-env vulkan1.1。
  build [--out 路径] [--ndk 目录]
      NDK 29 编 aarch64 可执行文件（-Wall -Wextra -Werror，链 libvulkan）。
  run <段目录> [--serial S] [--lower device|掩码 | --no-lower | --both device|掩码] [--timeout 秒]
      [--per-proc N] [--bin 路径] [--out 结果目录]
      adb push 段与可执行文件到 /data/local/tmp/pipeprobe/，adb shell 跑，收 JSON；--both 同一批跑两遍
      （不改写 / 改写）并列出表。
  table <不改写.jsonl> <改写.jsonl>
      把两次结果并列出表。
  pixel <片元.spv> <cases.json> [--shader 键] [--words 组:绑定] [--serial S] [--bin 路径] [--ndk 目录]
      像素对拍（android/tests/pipeprobe/pixprobe.c）：在手机上逐例画 1×1、读回 4 个 32 位字，与 cases.json 的期望逐位比。
      cases.json：{"cases": [{"case": 名, "shader": 键, "cb3_words": [...], "expect_rt0_u32x4": [4 个]}]}，
      --shader 只取该键的例（缺省全取）；字填进 --words 那个 uniform 缓冲（缺省 0:4 = 常量缓冲 3），其余缓冲全 0。
      期望由出例的一方手算，本工具只比对。退出 0 = 全部逐位相同。门禁里同一个 pixprobe 跑 lavapipe：tests/switch_chain_vk/run.py。
"""
import argparse
import collections
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[2]
PROBE_DIR = ROOT / 'android/tests/pipeprobe'
NVN_DIR = ROOT / 'android/native/nvn'
DEVICE_DIR = '/data/local/tmp/pipeprobe'
KIND_B_SPV = 52
MODEL_NAME = {0: 'vs', 1: 'tcs', 2: 'tes', 3: 'gs', 4: 'fs', 5: 'cs'}


def die(msg):
    print('【红】pipeprobe：' + msg, file=sys.stderr)
    sys.exit(1)


def find_tool(name, extra=()):
    p = shutil.which(name)
    if p:
        return p
    for d in extra:
        c = Path(d) / name
        if c.is_file() and os.access(str(c), os.X_OK):
            return str(c)
    return None


# ---------------------------------------------------------------- 抽段

def parse_idx(raw):
    """lib.idx：头 48 字节 + nshard×16 分片表 + n×24 记录 {u64 key; u8 kind; u8 shard_lo; u16 shard_hi; u32 len; u64 off}。"""
    if len(raw) < 48 or raw[:8] != b'S2ALIB\0\0':
        die('lib.idx 头不是 S2ALIB')
    ver, n, nshard = struct.unpack_from('<III', raw, 8)
    if ver != 1:
        die('lib.idx 版本 %d 不是 1' % ver)
    if len(raw) != 48 + 16 * nshard + 24 * n:
        die('lib.idx 长度 %d 与 %d 记录 / %d 分片对不上' % (len(raw), n, nshard))
    base = 48 + 16 * nshard
    recs = []
    for i in range(n):
        key, kind, lo, hi, ln, off = struct.unpack_from('<QBBHIQ', raw, base + 24 * i)
        recs.append((key, kind, lo | hi << 8, ln, off))
    return recs


def extract_library(s2arm, work, chain):
    """把 pack/shaders/direct/b-*-vk/ 下的 lib.idx 与 lib.NNN.pak 流式解到 work/；返回库目录。"""
    zstd = find_tool('zstd', ('/opt/homebrew/bin', '/usr/local/bin'))
    if not zstd:
        die('找不到 zstd（PATH / /opt/homebrew/bin / /usr/local/bin）')
    proc = subprocess.Popen([zstd, '-dc', str(s2arm)], stdout=subprocess.PIPE)
    libs = set()
    with tarfile.open(fileobj=proc.stdout, mode='r|') as tar:
        for m in tar:
            parts = m.name.lstrip('./').split('/')
            if len(parts) != 5 or parts[:3] != ['pack', 'shaders', 'direct'] or not m.isfile():
                continue
            lib = parts[3]
            if not (lib.startswith('b-') and lib.endswith('-vk')) or (chain and lib != 'b-%s-vk' % chain):
                continue
            if not (parts[4] == 'lib.idx' or (parts[4].startswith('lib.') and parts[4].endswith('.pak'))):
                continue
            libs.add(lib)
            dst = work / lib / parts[4]
            dst.parent.mkdir(parents=True, exist_ok=True)
            src = tar.extractfile(m)
            with open(dst, 'wb') as f:
                shutil.copyfileobj(src, f, 1 << 20)
    proc.stdout.close()
    if proc.wait() != 0:
        die('zstd 解压 %s 失败（rc=%d）' % (s2arm, proc.returncode))
    if not libs:
        die('%s 里没有 pack/shaders/direct/b-*-vk 离线库' % s2arm)
    if len(libs) > 1:
        die('%s 里有多份离线库 %s，用 --chain 选一份' % (s2arm, sorted(libs)))
    return work / libs.pop()


def entry_model(data):
    """第一个 OpEntryPoint 的执行模型；没有返回 None。"""
    nw = len(data) // 4
    p = 5
    while p < nw:
        w0 = struct.unpack_from('<I', data, 4 * p)[0]
        wc = w0 >> 16
        if wc == 0 or p + wc > nw:
            return None
        if w0 & 0xFFFF == 15 and wc >= 3:
            return struct.unpack_from('<I', data, 4 * p + 4)[0]
        p += wc
    return None


def build_host(tmp):
    cc = find_tool('cc') or find_tool('clang')
    if not cc:
        die('要本机 C 编译器（cc / clang）编 pipeprobe_host')
    exe = Path(tmp) / 'pipeprobe_host'
    subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(NVN_DIR),
                    str(PROBE_DIR / 'pipeprobe_host.c'), '-o', str(exe)], check=True)
    return exe


def classify(paths, mask, tmp):
    """{路径: (模型, 状态, 改写处数)}，用产品同一个头判。"""
    exe = build_host(tmp)
    r = subprocess.run([str(exe), 'classify', str(mask)], input='\n'.join(str(p) for p in paths) + '\n',
                       capture_output=True, text=True, check=True)
    out = {}
    for line in r.stdout.splitlines():
        path, model, st, n = line.rsplit(' ', 3)
        out[path] = (int(model), int(st), int(n))
    if len(out) != len(paths):
        die('分类程序只回了 %d / %d 段' % (len(out), len(paths)))
    return out


def cmd_extract(a):
    out = Path(a.outdir)
    if out.exists() and any(out.iterdir()):
        die('%s 已存在且非空；换一个目录' % out)
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='pipeprobe-', dir=a.workdir) as tmp:
        lib = extract_library(Path(a.s2arm), Path(tmp), a.chain)
        recs = parse_idx((lib / 'lib.idx').read_bytes())
        segs = [r for r in recs if r[1] == KIND_B_SPV]
        paks = {}
        stages = collections.Counter()
        for key, _kind, shard, ln, off in segs:
            f = paks.get(shard)
            if f is None:
                f = paks[shard] = open(lib / ('lib.%03d.pak' % shard), 'rb')
            f.seek(off)
            data = f.read(ln)
            if len(data) != ln or ln < 20 or data[:4] != b'\x03\x02\x23\x07':
                die('段 %016x（分片 %d 偏移 %d 长 %d）不是 SPIR-V' % (key, shard, off, ln))
            (out / ('%016x.spv' % key)).write_bytes(data)
            stages[MODEL_NAME.get(entry_model(data), '?')] += 1
        for f in paks.values():
            f.close()
        print('库 %s：%d 记录，%d 段 _b.spv（kind 52）；按阶段 %s' % (
            lib.name, len(recs), len(segs), dict(sorted(stages.items()))))
        if a.only_lowerable is not None:
            mask = int(a.only_lowerable, 0)
            files = sorted(out.glob('*.spv'))
            res = classify(files, mask, tmp)
            kept = collections.Counter()
            unsupported = collections.Counter()
            for p in files:
                model, st, _n = res[str(p)]
                if st == 1:
                    kept[MODEL_NAME.get(model, '?')] += 1
                    continue
                if st == -1:
                    unsupported[MODEL_NAME.get(model, '?')] += 1
                p.unlink()
            print('掩码 0x%x：会被改写 %d 段 %s；改写不了（原样交驱动）%d 段 %s；其余已删' % (
                mask, sum(kept.values()), dict(sorted(kept.items())),
                sum(unsupported.values()), dict(sorted(unsupported.items()))))


def cmd_reflect(a):
    """本机跑真机同一份布局反射；片元段生成的配对顶点着色器落盘并过 spirv-val。"""
    segs = sorted(Path(a.segdir).glob('*.spv'))
    if not segs:
        die('%s 里没有 *.spv' % a.segdir)
    out = Path(a.outdir)
    out.mkdir(parents=True, exist_ok=True)
    val = find_tool('spirv-val', ('/opt/homebrew/bin', '/usr/local/bin'))
    with tempfile.TemporaryDirectory(prefix='pipeprobe-') as tmp:
        exe = build_host(tmp)
        r = subprocess.run([str(exe), 'reflect', str(out)], input='\n'.join(str(p) for p in segs) + '\n',
                           capture_output=True, text=True, check=True)
    lines = r.stdout.splitlines()
    if len(lines) != len(segs):
        die('反射程序只回了 %d / %d 段' % (len(lines), len(segs)))
    verdict = collections.Counter()
    reasons = collections.Counter()
    for line in lines:
        _path, model, res, rest = line.split(' ', 3)
        stage = MODEL_NAME.get(int(model), '?')
        verdict[(stage, res)] += 1
        if res == 'skip':
            reasons[(stage, rest)] += 1
    print('反射：%d 段；%s' % (len(lines), ' '.join('%s/%s=%d' % (k[0], k[1], n) for k, n in sorted(verdict.items()))))
    for (stage, why), n in reasons.most_common(20):
        print('  跳过 %s ×%d：%s' % (stage, n, why))
    vss = sorted(out.glob('*.vs.spv'))
    print('生成配对顶点着色器 %d 个（%s）' % (len(vss), out))
    if not val:
        print('【红】找不到 spirv-val，配对顶点着色器没验', file=sys.stderr)
        sys.exit(1)
    bad = 0
    for p in vss:
        v = subprocess.run([val, '--target-env', 'vulkan1.1', str(p)], capture_output=True, text=True)
        if v.returncode != 0:
            bad += 1
            if bad <= 5:
                print('  spirv-val 不过 %s：%s' % (p.name, (v.stderr or v.stdout).strip().splitlines()[0]))
    print('spirv-val --target-env vulkan1.1：%d / %d 过，%d 不过' % (len(vss) - bad, len(vss), bad))
    if bad:
        sys.exit(1)


# ---------------------------------------------------------------- 编译

def resolve_ndk(arg):
    if arg:
        return Path(arg)
    r = subprocess.run(['bash', '-c', '. "$1" && s2a_ndk_resolve', '_', str(ROOT / 'android/tools/ndk_toolchain.sh')],
                       capture_output=True, text=True)
    if r.returncode != 0 or not r.stdout.strip():
        die('找不到固定版本 NDK（ANDROID_HOME / ~/Library/Android/sdk/ndk/<版本>）；用 --ndk 指定')
    return Path(r.stdout.strip())


def build_probe(out, ndk_arg):
    ndk = resolve_ndk(ndk_arg)
    r = subprocess.run(['bash', '-c', '. "$1" && s2a_ndk_clang "$2" 29', '_',
                        str(ROOT / 'android/tools/ndk_toolchain.sh'), str(ndk)], capture_output=True, text=True)
    cc = r.stdout.strip()
    if r.returncode != 0 or not Path(cc).is_file():
        die('NDK %s 里找不到 aarch64-linux-android29-clang' % ndk)
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(NVN_DIR),
                    str(PROBE_DIR / 'pipeprobe.c'), '-lvulkan', '-o', str(out)], check=True)
    print('已编 %s（%s）' % (out, cc))
    return out


def cmd_build(a):
    build_probe(a.out, a.ndk)
    print('已编本机分类助手', build_host(os.path.dirname(os.path.abspath(a.out))))   # reflect / run 分类用的本机 pipeprobe_host 一并编（门禁 android/test.sh 只编不跑，两份源都不烂）


# ---------------------------------------------------------------- 真机

def adb_cmd(a):
    adb = find_tool('adb', (os.path.expanduser('~/Library/Android/sdk/platform-tools'),
                            os.path.expanduser('~/Android/Sdk/platform-tools')))
    if not adb:
        die('找不到 adb')
    return [adb] + (['-s', a.serial] if a.serial else [])


def device_run(a, adb, lower_args, tag, outdir):
    """在手机上跑一遍，边跑边把 JSON 行写进 outdir/<tag>.jsonl；返回行列表。"""
    cmd = '%s/pipeprobe %s --timeout %d --per-proc %d %s/seg' % (
        DEVICE_DIR, ' '.join(lower_args), a.timeout, a.per_proc, DEVICE_DIR)
    print('== %s：adb shell %s' % (tag, cmd), flush=True)
    path = outdir / ('%s.jsonl' % tag)
    lines = []
    with open(path, 'w') as f:
        p = subprocess.Popen(adb + ['shell', cmd], stdout=subprocess.PIPE, text=True)
        for line in p.stdout:
            line = line.strip()
            if not line.startswith('{'):
                print(line, flush=True)
                continue
            f.write(line + '\n')
            f.flush()
            j = json.loads(line)
            lines.append(j)
            if 'key' in j and j.get('outcome') not in ('ok', 'skipped'):
                print('  %s %s %s vk=%s sig=%s %s' % (j['key'], j.get('stage'), j['outcome'], j.get('vkResult'),
                                                     j.get('signal'), j.get('detail', '')), flush=True)
            elif 'summary' in j or 'device' in j:
                print(line, flush=True)
        rc = p.wait()
    if rc != 0:
        print('【红】pipeprobe 退出码 %d（结果 %s）' % (rc, path), file=sys.stderr)
    if not any('summary' in j for j in lines):
        print('【红】%s 没有汇总行：进程中途断了，已收到的行在 %s' % (tag, path), file=sys.stderr)
    print('结果：%s' % path, flush=True)
    return lines


def print_table(base, low):
    b = {j['key']: j for j in base if 'key' in j}
    l = {j['key']: j for j in low if 'key' in j}
    keys = sorted(set(b) | set(l))
    print('%-16s %-5s %-9s %-9s %s' % ('key', 'stage', '不改写', '改写', '改写处数/状态'))
    pairs = collections.Counter()
    for k in keys:
        x, y = b.get(k, {}), l.get(k, {})
        ox, oy = x.get('outcome', '-'), y.get('outcome', '-')
        pairs[(x.get('stage') or y.get('stage'), ox, oy)] += 1
        print('%-16s %-5s %-9s %-9s %s/%s' % (k, x.get('stage') or y.get('stage'), ox, oy,
                                            y.get('lowered', '-'), y.get('lowerStatus', '-')))
    print('-- 计数（阶段 不改写→改写：段数）')
    for (st, ox, oy), n in sorted(pairs.items(), key=lambda t: (str(t[0][0]), t[0][1], t[0][2])):
        print('  %s %s→%s：%d' % (st, ox, oy, n))


def read_jsonl(path):
    return [json.loads(line) for line in open(path) if line.strip().startswith('{')]


def cmd_run(a):
    segdir = Path(a.segdir)
    segs = sorted(segdir.glob('*.spv'))
    if not segs:
        die('%s 里没有 *.spv' % segdir)
    outdir = Path(a.out)
    outdir.mkdir(parents=True, exist_ok=True)
    binp = Path(a.bin) if a.bin else build_probe(outdir / 'pipeprobe', a.ndk)
    adb = adb_cmd(a)
    subprocess.run(adb + ['shell', 'rm -rf %s/seg && mkdir -p %s' % (DEVICE_DIR, DEVICE_DIR)], check=True)
    subprocess.run(adb + ['push', str(binp), DEVICE_DIR + '/pipeprobe'], check=True, stdout=subprocess.DEVNULL)
    subprocess.run(adb + ['shell', 'chmod 755 %s/pipeprobe' % DEVICE_DIR], check=True)
    # 整目录一次推（adb sync 协议；远端 seg 不存在时目录本身落成 seg），推完核数目
    subprocess.run(adb + ['push', str(segdir), DEVICE_DIR + '/seg'], check=True, stdout=subprocess.DEVNULL)
    n = subprocess.run(adb + ['shell', 'ls %s/seg | grep -c "\\.spv$"' % DEVICE_DIR],
                       capture_output=True, text=True).stdout.strip()
    if n != str(len(segs)):
        die('手机上段数 %s ≠ 本机 %d' % (n, len(segs)))
    print('已推 %d 段与 %s 到 %s' % (len(segs), binp.name, DEVICE_DIR), flush=True)
    if a.both is not None:
        base = device_run(a, adb, ['--no-lower'], 'nolower', outdir)
        low = device_run(a, adb, ['--lower', a.both], 'lower', outdir)
        print_table(base, low)
    elif a.no_lower:
        device_run(a, adb, ['--no-lower'], 'nolower', outdir)
    else:
        device_run(a, adb, ['--lower', a.lower], 'lower', outdir)


def build_pixprobe(out, ndk_arg):
    ndk = resolve_ndk(ndk_arg)
    cc = subprocess.run(['bash', '-c', '. "$1" && s2a_ndk_clang "$2" 29', '_',
                         str(ROOT / 'android/tools/ndk_toolchain.sh'), str(ndk)], capture_output=True, text=True).stdout.strip()
    if not Path(cc).is_file():
        die('NDK %s 里找不到 aarch64-linux-android29-clang' % ndk)
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(PROBE_DIR),
                    str(PROBE_DIR / 'pixprobe.c'), '-lvulkan', '-o', str(out)], check=True)
    return Path(out)


def cmd_pixel(a):
    cases = [c for c in json.load(open(a.cases))['cases'] if a.shader is None or c['shader'] == a.shader]
    if not cases:
        die('cases.json 里没有%s的例' % ('键 %s ' % a.shader if a.shader else ''))
    work = Path(tempfile.mkdtemp(prefix='pixprobe-'))
    binp = Path(a.bin) if a.bin else build_pixprobe(work / 'pixprobe', a.ndk)
    (work / 'cases.txt').write_text(''.join('%d %s\n' % (i, ' '.join(str(w) for w in c['cb3_words'])) for i, c in enumerate(cases)))
    adb = adb_cmd(a)
    d = DEVICE_DIR + '/pixel'
    subprocess.run(adb + ['shell', 'rm -rf %s && mkdir -p %s' % (d, d)], check=True)
    for src, name in ((binp, 'pixprobe'), (Path(a.spv), 'frag.spv'), (work / 'cases.txt', 'cases.txt')):
        subprocess.run(adb + ['push', str(src), '%s/%s' % (d, name)], check=True, stdout=subprocess.DEVNULL)
    r = subprocess.run(adb + ['shell', 'chmod 755 {0}/pixprobe && {0}/pixprobe {0}/frag.spv {0}/cases.txt --words {1}'.format(d, a.words)],
                       capture_output=True, text=True)
    lines = r.stdout.splitlines()
    if r.returncode or not lines or not lines[0].startswith('device '):
        die('pixprobe 退出 %d：%s' % (r.returncode, (r.stdout + r.stderr).strip()[-400:]))
    print(lines[0])
    got = {int(p[0]): [int(x) for x in p[1:]] for p in (l.split() for l in lines[1:]) if len(p) == 5}
    bad = 0
    for i, c in enumerate(cases):
        g, w = got.get(i), c['expect_rt0_u32x4']
        bad += g != w
        print('%s\t%s\t读回 %s\t期望 %s\t%s' % (c['shader'], '逐位对' if g == w else '不对', g, w, c['case']))
    print('%d/%d 例逐位对' % (len(cases) - bad, len(cases)))
    sys.exit(1 if bad else 0)


def cmd_table(a):
    print_table(read_jsonl(a.nolower), read_jsonl(a.lower))


def main():
    P = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = P.add_subparsers(dest='cmd', required=True)
    e = sub.add_parser('extract', help='从 .s2arm 抽 _b.spv 段')
    e.add_argument('s2arm')
    e.add_argument('outdir')
    e.add_argument('--chain', help='离线库链版本（b-<链>-vk），包里多份库时必填')
    e.add_argument('--only-lowerable', metavar='MASK', help='只留该 supportedStages 掩码下会被改写的段，如 0x30')
    e.add_argument('--workdir', help='解压暂存目录（缺省系统临时目录；放得下离线库原样大小，0100F2C0115B6000 约 1.2 GB）')
    e.set_defaults(fn=cmd_extract)
    f = sub.add_parser('reflect', help='本机跑布局反射，片元段配对顶点着色器落盘过 spirv-val')
    f.add_argument('segdir')
    f.add_argument('outdir')
    f.set_defaults(fn=cmd_reflect)
    b = sub.add_parser('build', help='NDK 编真机探针，并编本机分类助手 pipeprobe_host')
    b.add_argument('--out', default=str(PROBE_DIR / 'build/pipeprobe'))
    b.add_argument('--ndk')
    b.set_defaults(fn=cmd_build)
    r = sub.add_parser('run', help='推到手机跑')
    r.add_argument('segdir')
    r.add_argument('--serial')
    g = r.add_mutually_exclusive_group()
    g.add_argument('--lower', default='device', help='device（手机自己的 supportedStages）或掩码，缺省 device')
    g.add_argument('--no-lower', action='store_true')
    g.add_argument('--both', metavar='LOWER', help='先 --no-lower 再 --lower LOWER，并列出表')
    r.add_argument('--timeout', type=int, default=30, help='每段超时秒数，缺省 30')
    r.add_argument('--per-proc', type=int, default=1,
                   help='一个子进程连跑几段（缺省 1 = 每段独立进程；整库定位可调大，崩的段会单独重跑确认）')
    r.add_argument('--bin', help='已编好的 pipeprobe（缺省现编）')
    r.add_argument('--ndk')
    r.add_argument('--out', default=str(PROBE_DIR / 'build/out'),
                   help='结果目录（缺省 android/tests/pipeprobe/build/out，已被 .gitignore 的 build/ 覆盖）')
    r.set_defaults(fn=cmd_run)
    t = sub.add_parser('table', help='两次结果并列')
    t.add_argument('nolower')
    t.add_argument('lower')
    t.set_defaults(fn=cmd_table)
    x = sub.add_parser('pixel', help='像素对拍：手机上逐例画 1 像素读回，与期望逐位比')
    x.add_argument('spv')
    x.add_argument('cases')
    x.add_argument('--shader', help='只取 cases.json 里这个键的例')
    x.add_argument('--words', default='0:4', help='例的字填进哪个 uniform 缓冲（组:绑定），缺省 0:4')
    x.add_argument('--serial')
    x.add_argument('--bin', help='已编好的 pixprobe（缺省现编）')
    x.add_argument('--ndk')
    x.set_defaults(fn=cmd_pixel)
    a = P.parse_args()
    a.fn(a)


if __name__ == '__main__':
    main()
