#!/usr/bin/env python3
"""程序创建信号接线：ProgramSetShaders 在安卓 / 鸿蒙 / 苹果三端都调 nvn_be_pair_prefetch。

安卓 / 鸿蒙上它由回放层（graphics/nvn/replay/rp_entry.c）转给规范预热（nvk_gfx_canon_hint），
把这个程序的阶段对提到预热队首。12-16 之前这行外面套着只在苹果上编的条件，
安卓局日志「规范预热提前建：按程序创建 0 份」：信号一次没送到，单测只测了接收端。
这里取出 nvnProgramSetShaders 的函数体，按各端的宏只做预处理，核调用在每一端都留着；
再把调用包进旧的条件做负对照，安卓 / 鸿蒙必须判出缺。
"""
import os, pathlib, re, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / 'graphics/nvn/gfx/nvn/hle_nvn.c'
CALL = re.compile(r'\bnvn_be_pair_prefetch\s*\(')
TARGETS = (('安卓', ['-D__ANDROID__']), ('鸿蒙', ['-D__OHOS__']), ('苹果', ['-D__APPLE__']))

def body(text):
    m = re.search(r'^NVN\(nvnProgramSetShaders,.*?\{\n(.*?)^\}', text, re.S | re.M)
    if not m: sys.exit('【红】hle_nvn.c 里找不到 nvnProgramSetShaders 的函数体')
    return m.group(1)

def calls(fragment, defs, d):
    f = pathlib.Path(d) / 'frag.c'
    f.write_text(fragment)
    out = subprocess.run([os.environ.get('CC', 'cc'), '-E', '-P', '-undef', *defs, str(f)],
                         check=True, capture_output=True, text=True).stdout
    return len(CALL.findall(out))   # -E 已去掉注释，剩下的就是会编进去的调用

def main():
    frag = body(SRC.read_text(encoding='utf-8'))
    red = 0
    with tempfile.TemporaryDirectory() as d:
        for name, defs in TARGETS:
            n = calls(frag, defs, d)
            ok = n == 1
            red += not ok
            print(f'{"✓" if ok else "【红】"} {name}：期望 ProgramSetShaders 调 nvn_be_pair_prefetch 1 次 → 读到 {n} 次')
        # 负对照：调用包回旧条件（只在苹果上编），安卓 / 鸿蒙必须读到 0 次
        neg = re.sub(r'^(.*\bnvn_be_pair_prefetch\s*\(.*)$',
                     r'#if !defined(__ANDROID__) && !defined(__OHOS__)\n\1\n#endif', frag, count=1, flags=re.M)
        print('【负对照开始】')
        for name, defs in TARGETS[:2]:
            n = calls(neg, defs, d)
            ok = n == 0
            red += not ok
            print(f'{"✓" if ok else "【红】"} 负对照（{name}，调用套回只在苹果上编的条件）：期望读到 0 次 → 读到 {n} 次')
        print('【负对照结束】')
    print(f'程序创建信号接线：{len(TARGETS) + 2} 项检查，{red} 项红')
    return 1 if red else 0

if __name__ == '__main__':
    sys.exit(main())
