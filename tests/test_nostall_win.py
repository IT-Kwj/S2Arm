#!/usr/bin/env python3
"""无进展看门狗（tools/nostall.py）在 Windows 上被外层直接结束时，命令那棵树要跟着全没。

来由（12-21）：graphics/tools/direct/extract.py 直连抽取失败后对后台 S2Arm 抽取那一路的看门狗调 Popen.terminate()。
Windows 上那就是 TerminateProcess，看门狗的信号转发不会跑，死的只有看门狗本身：nxsh_extract 和它起的 7 个 gamedec 在出包收尾后照跑。

期望（按规则手写，不跑被测实现推）：
  ① 看门狗起一个 Python，它再起一个孙进程，两个都睡着；外层对看门狗 TerminateProcess（Popen.terminate）→ 10 秒内子、孙两个进程都不在
  ② 命令自己的退出码原样透传（命令退 7 → 看门狗退 7）
  ③ 命令的标准输出照常进调用方给的文件（看门狗没有吞掉、也没有另开控制台）
  ④（各平台）作业对象封装能按文件路径装上（只把 tools 放进 sys.path、pack 不在 sys.path 上）
①②③ 只在 Windows 上跑；Mac / Linux 走原来的 subprocess.Popen，行为不变，由 tests/nostall_test.sh 覆盖。
负对照（12-21 实做过）：把 tools/nostall.py 的 Windows 分支改回 subprocess.Popen(cmd) → ① 不通（子、孙进程都还活着）。"""
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

R = Path(__file__).resolve().parents[1]
NOSTALL = R / 'tools' / 'nostall.py'
WIN = sys.platform == 'win32'

# 子进程：起孙进程（睡 120 秒），把自己和孙进程的进程号写进文件，自己也睡 120 秒
CHILD = r'''
import subprocess, sys, time
g = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(120)'])
open(sys.argv[1], 'w').write(f'{__import__("os").getpid()} {g.pid}\n')
time.sleep(120)
'''


def alive(pid):
    """进程还在？Windows 上按句柄读退出码（STILL_ACTIVE = 259）；os.kill(pid, 0) 在 Windows 上会真的结束进程，不能拿来探活"""
    import ctypes
    from ctypes import wintypes as w
    k = ctypes.windll.kernel32
    k.OpenProcess.restype = w.HANDLE
    k.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
    k.GetExitCodeProcess.argtypes = [w.HANDLE, ctypes.POINTER(w.DWORD)]
    k.CloseHandle.argtypes = [w.HANDLE]
    h = k.OpenProcess(0x1000, False, pid)   # PROCESS_QUERY_LIMITED_INFORMATION
    if not h:
        return False
    try:
        code = w.DWORD()
        return bool(k.GetExitCodeProcess(h, ctypes.byref(code))) and code.value == 259
    finally:
        k.CloseHandle(h)


def kill(pid):
    """收尾：修前（负对照）留下的孤儿按进程号结束，不让单测自己留进程"""
    import ctypes
    from ctypes import wintypes as w
    k = ctypes.windll.kernel32
    k.OpenProcess.restype = w.HANDLE
    k.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
    k.TerminateProcess.argtypes = [w.HANDLE, w.UINT]
    k.CloseHandle.argtypes = [w.HANDLE]
    h = k.OpenProcess(0x0001, False, pid)   # PROCESS_TERMINATE
    if h:
        k.TerminateProcess(h, 1)
        k.CloseHandle(h)


class WinprocLoad(unittest.TestCase):
    def test_load_by_path(self):
        """④ 只把 tools 放进 sys.path（pack 不在上面）也能按文件路径装上作业对象封装、拿到 popen"""
        sys.path.insert(0, str(R / 'tools'))
        try:
            import nostall
            m = nostall.winproc()
        finally:
            sys.path.remove(str(R / 'tools'))
        self.assertTrue(callable(getattr(m, 'popen', None)))


@unittest.skipUnless(WIN, '只在 Windows 上跑：TerminateProcess 不走信号转发')
class WinTree(unittest.TestCase):
    def test_terminate_takes_tree(self):
        """① 外层 TerminateProcess 看门狗 → 子、孙进程 10 秒内都不在"""
        with tempfile.TemporaryDirectory() as t:
            pids = Path(t) / 'pids.txt'
            p = subprocess.Popen([sys.executable, str(NOSTALL), '600', '--', sys.executable, '-c', CHILD, str(pids)])
            got = []
            try:
                end = time.monotonic() + 30
                while time.monotonic() < end and not got:
                    if pids.is_file() and pids.read_text().strip():
                        got = [int(x) for x in pids.read_text().split()]
                    else:
                        time.sleep(0.2)
                self.assertEqual(len(got), 2, '子进程 30 秒内没写出自己和孙进程的进程号')
                self.assertTrue(all(alive(x) for x in got), '结束看门狗之前子、孙进程应都活着')
                p.terminate()   # Windows：TerminateProcess，看门狗的信号处理不会跑
                p.wait(timeout=10)
                end = time.monotonic() + 10
                while time.monotonic() < end and any(alive(x) for x in got):
                    time.sleep(0.2)
                left = [x for x in got if alive(x)]
                self.assertEqual(left, [], f'看门狗被结束后命令那棵树还有进程活着：{left}')
            finally:
                if p.poll() is None:
                    p.kill()
                for x in got:
                    if alive(x):
                        kill(x)

    def test_exit_code_passthrough(self):
        """② 命令退 7 → 看门狗退 7"""
        r = subprocess.run([sys.executable, str(NOSTALL), '600', '--', sys.executable, '-c', 'import sys; sys.exit(7)'], timeout=60)
        self.assertEqual(r.returncode, 7)

    def test_stdout_to_file(self):
        """③ 命令的标准输出照常进调用方给的文件"""
        with tempfile.TemporaryDirectory() as t:
            log = Path(t) / 'out.log'
            with open(log, 'wb') as f:
                r = subprocess.run([sys.executable, str(NOSTALL), '600', '--', sys.executable, '-c', 'print("nostall-win-ok")'],
                                   stdout=f, stderr=subprocess.STDOUT, timeout=60)
            self.assertEqual(r.returncode, 0)
            self.assertIn('nostall-win-ok', log.read_text(encoding='utf-8', errors='replace'))


if __name__ == '__main__':
    unittest.main(verbosity=2)
