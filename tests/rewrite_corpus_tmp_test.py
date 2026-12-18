#!/usr/bin/env python3
"""改写器语料执行器（tests/rewrite_corpus/run.py）的临时目录随进程走：正常结束、异常、SIGTERM（timeout 发的）、SIGINT、
当脚本跑，五种退出之后 TMPDIR 里都不剩 rwc*。负对照：换回旧写法 mkdtemp（不删）五种都必须剩下；只去掉 SIGTERM 接管则只有 SIGTERM 剩下。
每种都在独立的空 TMPDIR 里跑子进程，读的是 TMPDIR 里 rwc* 的个数，不看被测代码自己的说法。退出码 0 = 期望全对上。"""
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
RUN = ROOT / "tests/rewrite_corpus/run.py"
NEW = "_TD = tempfile.TemporaryDirectory(prefix='rwc'); T = _TD.name\n"
OLD = "T = tempfile.mkdtemp(prefix='rwc')\n"
SIG = "if signal.getsignal(signal.SIGTERM) is signal.SIG_DFL"
# 子进程：按路径导入执行器（同十几支单测的导法），往 T 里写个文件，再按模式退出
DRIVER = r"""
import importlib.util, os, signal, sys, time
# SIGINT 场景模拟交互式 Ctrl-C：门禁从非交互 shell 后台起单测，SIGINT 继承成「忽略」，Python 不装 Ctrl-C 处理、信号到了也不退
#   （那种环境 Ctrl-C 根本杀不掉进程，谈不上收尾）。这里显式装回 Python 的缺省处理，和终端里按 Ctrl-C 的条件一致
signal.signal(signal.SIGINT, signal.default_int_handler)
spec = importlib.util.spec_from_file_location('corpus', sys.argv[1]); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
open(os.path.join(m.T, 'x'), 'w').write('x')
print('ready', flush=True)
if sys.argv[2] == 'exc': raise RuntimeError('故意抛')
if sys.argv[2] == 'wait': time.sleep(120)
"""
MODES = ("正常结束", "异常", "SIGTERM", "SIGINT", "当脚本跑")


def left_after(run_py, mode):
    """返回 TMPDIR 里剩的 rwc* 个数；子进程没真走到建好临时目录（导入失败等）就抛错——那样「剩 0 个」什么也没证"""
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="rwctest-"))
    try:
        env = dict(os.environ, TMPDIR=str(tmp))
        if mode == "当脚本跑":   # 用例名前缀谁都不匹配：一例不跑，走完 __main__ 正常退出
            r = subprocess.run([sys.executable, str(run_py), "/nonexistent-rewriter", "__no_such_case__"], env=env,
                               capture_output=True, text=True, timeout=120)
            if r.returncode != 0 or "rewrite_corpus：0 例" not in r.stdout:
                raise RuntimeError(f"当脚本跑没走完 __main__：rc={r.returncode} {r.stdout[-300:]}{r.stderr[-300:]}")
        else:
            arg = {"正常结束": "ok", "异常": "exc"}.get(mode, "wait")
            p = subprocess.Popen([sys.executable, "-c", DRIVER, str(run_py), arg], env=env,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            try:
                line = p.stdout.readline().strip()
                if line != "ready":
                    raise RuntimeError(f"子进程没走到建好临时目录：{p.stderr.read()[-400:]}")
                if mode in ("SIGTERM", "SIGINT"):
                    p.send_signal(signal.SIGTERM if mode == "SIGTERM" else signal.SIGINT)
                p.wait(timeout=60)
            finally:   # 出错 / 超时也收掉子进程（12-18 门禁那次 SIGINT 没退、子进程留着，门禁实读到一个 rwc*）
                if p.poll() is None:
                    p.kill(); p.wait(timeout=30)
        time.sleep(0.2)
        return len(list(tmp.glob("rwc*")))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    src = RUN.read_text(encoding="utf-8")
    if src.count(NEW) != 1 or src.count(SIG) != 1:
        print("🔴 run.py 里找不到临时目录随进程走的写法（锚点变了，单测跟着改）")
        return 1
    fails = 0
    with tempfile.TemporaryDirectory(prefix="rwctest-mut-") as d:
        mut = pathlib.Path(d) / "run.py"   # 旧写法放在 cases.py 旁边：执行器从自己目录导 cases
        mut.write_text(src.replace(NEW, OLD), encoding="utf-8")
        shutil.copy(RUN.parent / "cases.py", pathlib.Path(d) / "cases.py")
        nosig = pathlib.Path(d) / "nosig" / "run.py"   # 只去掉 SIGTERM 接管：只有 SIGTERM 那种剩下
        nosig.parent.mkdir()
        nosig.write_text(src.replace(SIG, "if False and " + SIG[3:], 1), encoding="utf-8")
        shutil.copy(RUN.parent / "cases.py", nosig.parent / "cases.py")
        for label, path, want in (("现写法", RUN, 0), ("负对照·旧写法 mkdtemp", mut, 1), ("负对照·不接管 SIGTERM", nosig, None)):
            if label == "负对照·旧写法 mkdtemp":
                print("【负对照开始】", flush=True)
            for mode in MODES:
                n = left_after(path, mode)
                w = (1 if mode == "SIGTERM" else 0) if label.endswith("SIGTERM") else want
                ok = n == w
                fails += not ok
                print(f"{'✓' if ok else '✗'} {label} {mode}：期望剩 rwc* {w} 个 → 剩 {n} 个")
    print("【负对照结束】")
    print("✅ 语料执行器临时目录随进程走" if not fails else f"🔴 {fails} 项不符")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
