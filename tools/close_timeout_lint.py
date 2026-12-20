#!/usr/bin/env python3
"""夹具 close 时限守卫（12-19：门禁机忙时 teximg-pre 的 nvn_gpu_close(5 秒) 回 TIMEOUT「跨局预建仍在进行，可再调一次」，
夹具当失败判红，复跑又绿）。规矩（android/tests/vk/vk_die.h）：夹具等自己的 GPU 活用 S2A_TEST_FENCE_NS，测超时 / 时限语义的才用短时限。

判法（静态，按行）：nvn_gpu_close(<时限>, …) 的时限
  - S2A_TEST_FENCE_NS、0、或字面值 ≥ 100 秒 → 不报
  - 其余（短的字面值、别的名字）：本行或往下 4 行里有 NVN_GPU_E_TIMEOUT（断言就是要它超时），或本行带「时限语义」注释 → 不报；否则报
范围：git 跟踪的 android/tests/vk 下 .c / .h / .inc（也可在命令行直接给文件）。
用法：close_timeout_lint.py [文件…]   退出 0 = 没有；1 = 逐条点名「文件:行: 原文」
"""
import re
import subprocess
import sys

CALL = re.compile(r"nvn_gpu_close\(\s*([^,()]+(?:\([^()]*\))?)\s*,")
FENCE_NS = 100_000_000_000


def literal_ns(arg):
    m = re.fullmatch(r"(?:UINT64_C\()?\s*(\d+)\s*(?:[uU]?[lL]{0,2})\)?", arg.strip())
    return int(m.group(1)) if m else None


def bad_lines(path):
    lines = open(path, encoding="utf-8", errors="replace").read().split("\n")
    for i, line in enumerate(lines):
        for m in CALL.finditer(line):
            arg = m.group(1).strip()
            if arg == "S2A_TEST_FENCE_NS":
                continue
            ns = literal_ns(arg)
            if ns is not None and (ns == 0 or ns >= FENCE_NS):
                continue
            if "时限语义" in line or any("NVN_GPU_E_TIMEOUT" in l for l in lines[i:i + 5]):
                continue
            yield i + 1, line.strip()


def main(argv):
    files = argv or [f for f in subprocess.run(["git", "ls-files", "android/tests/vk"], capture_output=True, text=True,
                                               check=True).stdout.split() if f.endswith((".c", ".h", ".inc"))]
    hits = [f"{f}:{n}: {t}" for f in files for n, t in bad_lines(f)]
    for h in hits:
        print(h)
    if hits:
        print(f"↑ {len(hits)} 处 close 写死短时限：等自己的 GPU 活用 S2A_TEST_FENCE_NS；真要测时限，就断言 NVN_GPU_E_TIMEOUT 或在本行注明「时限语义」",
              file=sys.stderr)
    return 1 if hits else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
