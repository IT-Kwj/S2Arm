#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""版本化产物根的命令行入口：pack/roots.sh 的各函数只转调这里，判定与写法只在 pack/orch/roots.py 一份（三个平台同一实现）。

  cur <款>                现行版本的实际目录（取现行：钉住它、顺手回收；私有根没有现行时从共享现行起步）；没有 → 返回 1
  cur-in <产物根> <款>    只解析现行（老形式当场迁移成指针文件），不钉、不回收、不起步：只读的工具用它
  begin <款> <标签>       开事务：打印 <款>@<标签>.tmp（ROOT_OWN_ROMFS=1：要改 RomFS 的阶段拿一份自己的真目录；
                          ROOT_RESEED=1：播种，现行 RomFS 认不出就不克隆、由播种重建）
  cur-ok <款>             有现行且它的 RomFS 认得出 → 0；否则打印原因、返回 1（一键出包据此决定重播种）
  commit <款> <标签>      提交并切现行（ROOT_REPLAY="<路径…>"：现行在本阶段期间变了时，把这些路径重放到新现行上）
  abort <款> <标签>       删在途事务
  tag <款> <标签>         没用过的版本标签（占用就加 -2、-3…）
  gc <款>                 回收（S2A_ROOT_GC_FORCE=1 越过 10 分钟节流）
  sweep [款…]             清没有版本指向的 RomFS 身份（不给款 = 存储里全部款）
  shared                  S2A_ROOTS 是共享根 → 0（写守卫：解析失败也按共享算）
  identity                包身份用：两边都解析成功且是同一路径才算共享 → 0；解析失败 = 私有（实验身份）
  lock-key <款>           同款刷新锁的键：共享根是款名，否则 <款>@<产物根实际路径的摘要>
  drain <产物根>          删回收目录里的旧版本（提交 / 回收后另起、脱离调用方的进程跑）
产物根 = S2A_ROOTS（缺省共享根）。钉与 .root_pid 记调用脚本（S2A_ROOT_OWNER_PID，roots.sh 传 $$）。失败：stderr 一行【红】，返回 1。"""
import hashlib
import os
from pathlib import Path
import subprocess
import sys

# 本入口跑起来要的仓库文件（相对仓库根）：单测在临时假仓库里搭最小环境时按它拷（python3 pack/roots_cli.py deps，导入前就答，假仓库里还没有这些也能问）
DEPS = ('pack/roots.sh', 'pack/roots_cli.py', 'pack/share_std.py', 'pack/orch/__init__.py', 'pack/orch/roots.py', 'pack/orch/current.py',
        'pack/orch/shortroot.py', 'pack/orch/winlong.py', 'pack/orch/dirrename.py', 'pack/jobs/filelock.py',
        'graphics/nvn/tools/romfs_list.py', 'tools/pool_workers.py')
if sys.argv[1:] == ['deps']:
    print('\n'.join(DEPS))
    sys.exit(0)
REPO = Path(__file__).resolve().parents[1]
sys.path[0] = str(REPO)   # 以脚本方式跑（python3 -I）：包从仓库根导入，不让 pack/ 下的模块名盖住标准库
from pack.orch import current as curptr, roots as R   # noqa: E402
from graphics.nvn.tools import romfs_list   # noqa: E402
from pack.jobs import filelock   # noqa: E402


def _detach_drain(roots):
    """旧版本删除另起进程、脱离调用方（调用方的 wait 不等它；11-05 收尾在提交锁里删整根，出包 331 秒里 234 秒没计时）。
    精简模式当场删：后台进程在手机上会被系统按后台子进程上限回收杀掉，回收目录只进不出"""
    if R.lean():
        roots.drain_trash(budget=float('inf'))
        return
    subprocess.Popen([sys.executable, '-B', '-I', __file__, 'drain', str(roots.path)], start_new_session=True,
                     stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def _resolved(path):
    """软链按物理路径解析；还不存在的（首次出包）与悬空软链按目标路径算；循环软链 = 解析失败（None）。
    先严格解析：3.13 起非严格解析遇到循环软链不报错、原样返回，分不出来"""
    try:
        return Path(path).resolve(strict=True)
    except FileNotFoundError:
        pass
    except (OSError, RuntimeError):
        return None
    try:
        return Path(path).resolve(strict=False)
    except (OSError, RuntimeError):
        return None


def main(argv):
    cmd, args = argv[0], argv[1:]
    env = os.environ
    shared_path = Path(env.get('S2A_ROOTS_SHARED') or Path(env.get('S2A_RUN_ROOT', Path.home() / '.s2arm/run')) / 's2arm/roots')
    root = Path(env.get('S2A_ROOTS') or shared_path)
    if cmd == 'cur-in':
        r, game = Path(args[0]), args[1]
        R.component(game)
        found = curptr.resolve(r, game, lock=lambda: filelock.held(r / f'.{game}.commit.lock', wait_s=600, poll=0.05)) if r.is_dir() else None
        if found is None:
            return 1
        print(found)
        return 0
    if cmd in ('shared', 'identity', 'lock-key'):
        a, b = _resolved(root), _resolved(shared_path)
        same = a is not None and a == b
        if cmd == 'shared':
            return 0 if same or a is None or b is None else 1
        if cmd == 'identity':
            return 0 if same else 1
        print(args[0] if same else f'{args[0]}@{hashlib.sha1(str(a or root).encode()).hexdigest()[:12]}')
        return 0
    if cmd == 'drain':
        R.Roots(args[0], shared=False).drain_trash(budget=float('inf'))
        return 0
    roots = R.Roots(root)
    if cmd == 'cur':
        game = args[0]
        found = roots.cur(game, pin=False)
        roots.gc(game, force=env.get('S2A_ROOT_GC_FORCE') == '1')
        if found is None:
            return 0   # 没有现行：不打印、返回 0（调用方判空）；查不了（异常、缺 python3）才非 0
        roots.pin(found)
        print(found)
        return 0
    if cmd == 'gc':
        roots.gc(args[0], force=env.get('S2A_ROOT_GC_FORCE') == '1')
        _detach_drain(roots)
        return 0
    if cmd == 'cur-ok':
        found = roots.cur(args[0], pin=False)
        why = '没有现行' if found is None else roots.romfs_why(found, args[0])
        if why:
            print(why)
        return 1 if why else 0
    if cmd == 'begin':
        tx = roots.begin(args[0], args[1], own_romfs=bool(env.get('ROOT_OWN_ROMFS')), reseed=env.get('ROOT_RESEED') == '1')
        print(tx.path)
        return 0
    if cmd in ('commit', 'abort'):
        game, tag = args
        R.component(game); R.component(tag)
        path = roots.path / f'{game}@{tag}.tmp'
        if cmd == 'abort':
            if os.path.lexists(path):
                R.remove_owned(path)
            return 0
        if not path.is_dir():
            raise R.Conflict(f'没有 {path}（先 root_begin）')
        tx = R.Transaction(roots, game, tag, path)
        tx.drain = False
        tx.commit(replay=tuple(env.get('ROOT_REPLAY', '').split()))
        _detach_drain(roots)
        return 0
    if cmd == 'tag':
        print(roots.tag(args[0], args[1]))
        return 0
    if cmd == 'sweep':
        store = roots.path / '.romfs_store'
        for game in args or (sorted(n for n in romfs_list.listdir(store) if romfs_list.is_dir(store / n)) if romfs_list.is_dir(store) else ()):
            try:
                with roots.locked(game, timeout=600):
                    roots.sweep(game)
            except TimeoutError:
                print(f'【黄】{game} RomFS 清扫拿不到提交锁，这次不清', file=sys.stderr)
        _detach_drain(roots)
        return 0
    print(f'【红】roots_cli.py 不认识的子命令 {cmd}', file=sys.stderr)
    return 2


if __name__ == '__main__':
    try:
        sys.exit(main(sys.argv[1:]))
    except (R.UnsafeRoot, R.Conflict, OSError, TimeoutError, ValueError, subprocess.CalledProcessError) as e:
        what = ' '.join(sys.argv[1:3])
        print(f'【红】产物根 {what}：{e}', file=sys.stderr)
        sys.exit(1)
