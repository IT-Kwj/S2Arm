#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""随包 Rust 程序的编译器版本：按平台钉，唯一出处。

出包 / 门禁里所有 cargo、rustc 都按它走（经 rustup 的 RUSTUP_TOOLCHAIN 显式选，优先于 rustup default 与 rust-toolchain 文件），
不吃机器的缺省工具链——缺省会随 `rustup update` / 别人 `rustup default` 悄悄变（12-23：一台发版机缺省成了 1.100.0，钉的是 1.94.0）。
读它的：tools/plumesign_build.py、launchers/linux/build_portable.sh、launchers/macos/bundle_engine.py、
launchers/windows/bundle_prepare_win.py、launchers/linux/bundle_prepare_linux.py、tests/pc_selfsign_test.sh。
钉值按组件分开（12-23：发版用什么，钉的就是什么），各取自 0.8.5 发版件里实际的编译器（Rust 程序里 /rustc/<提交> 路径认版本）：
  plumesign（自编 Impactor，ThirdParty/Impactor/）：Mac 1.94.0、Windows / Linux 1.99.1
  engine（引擎组件 Binaries/Prepare 的 s2a-devpush、s2a-selfsign）：Mac 1.100.0、Windows / Linux 1.99.1
换版本要重核随包产物（plumesign 另要改 pack/jobs/impactor.py 的 BUNDLED 哈希）。

  python3 tools/rust_pin.py [engine|plumesign] [win32|darwin|linux]   # 打印钉的版本（缺省 engine、本机平台）
"""
import os
import subprocess
import sys

PINS = {
    "plumesign": {"win32": "1.99.1", "darwin": "1.94.0", "linux": "1.99.1"},
    "engine": {"win32": "1.99.1", "darwin": "1.100.0", "linux": "1.99.1"},
}
RUSTC = PINS["plumesign"]   # tools/plumesign_build.py 按平台读


def plat():
    return "win32" if os.name == "nt" else ("linux" if sys.platform.startswith("linux") else sys.platform)


def want(p=None, comp="engine"):
    v = PINS.get(comp, {}).get(p or plat())
    if not v:
        raise SystemExit(f"【红】tools/rust_pin.py 没钉组件 {comp} 在平台 {p or plat()} 的 Rust 版本")
    return v


def env(base=None, comp="engine"):
    """base（缺省当前环境）加上 RUSTUP_TOOLCHAIN=该组件本平台钉的版本：交给跑 cargo / rustc 的子进程"""
    return dict(os.environ if base is None else base, RUSTUP_TOOLCHAIN=want(comp=comp))


def verify(cargo="cargo", e=None, comp="engine"):
    """按 e（缺省 env(comp=comp)）实际会用到的 rustc 是不是该组件钉的版本：对 → ''，不对 / 跑不了 → 红因。
    rustc 取 cargo 同目录那个（rustup 代理成对装），不在就按 PATH。不是 rustup 管的 cargo（如 Homebrew rust）认不了 RUSTUP_TOOLCHAIN，这里会对不上而红"""
    e = env(comp=comp) if e is None else e
    d = os.path.dirname(cargo)
    rustc = os.path.join(d, "rustc.exe" if os.name == "nt" else "rustc") if d else "rustc"
    try:
        p = subprocess.run([rustc, "--version"], capture_output=True, text=True, env=e, timeout=600)
    except (OSError, subprocess.TimeoutExpired) as x:
        return f"跑不了 {rustc} --version：{x}"
    got = (p.stdout.split() + ["", ""])[1] if p.returncode == 0 else ""
    w = want(comp=comp)
    if got != w:
        return (f"Rust 版本 {got or '取不到'}（{rustc}，rc={p.returncode} {p.stderr.strip()[:200]}），{comp} 在本平台钉的是 {w}"
                f"（tools/rust_pin.py；rustup toolchain install {w} --profile minimal）")
    return ""


if __name__ == "__main__":
    a = sys.argv[1:]; comp = a.pop(0) if a and a[0] in PINS else "engine"
    print(want(a[0] if a else None, comp))
