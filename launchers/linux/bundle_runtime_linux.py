#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Linux 启动器随包运行时（同 launchers/windows/bundle_runtime_win.py 的口径）。在 x86_64 Linux 出包机上：
  python3 launchers/linux/bundle_runtime_linux.py <目标> --python <Python 安装根> [--zstd <zstd 可执行文件>]
→ <目标>/Runtime/（不许已存在：不混旧件）：
  python/        给的 Python ≥ 3.12 安装根整份拷入（要可搬：bin/python3 + 对应版本的标准库同根、libpython 静态链接或随根，
                 如 python.org 源码 ./configure --prefix=<根> 编的那种）；钉版 capstone / lz4 / numpy / Pillow / zstandard
                 （launchers/macos/requirements-runtime.txt）要已装进它的 site-packages，这里只核、不联网装；
                 根里的软链：指向根内的保留（绝对链改相对），指向根外（出包机路径）的换成目标内容
  zstd/          钉版 zstd 命令行（pack/orch/stages.py LAYOUT_ZSTD；缺省取 PATH 上的 zstd）+ LICENSE（同目录或 programs/ 的源码根）
  s2arm_env.sh   出包作业的环境（launchers/linux/s2arm_env.sh）：启动器起作业前 source 它
  licenses/      Python / zstd / 改写器固定依赖的许可原文
  versions.json  各件版本
不带 .NET（C# 件是 NativeAOT 单文件，见 bundle_prepare_linux.py）、不带 bash（Linux 自带 /bin/bash）。
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
ENV_SCRIPT = ROOT / "launchers/linux/s2arm_env.sh"
PINS = ROOT / "launchers/macos/requirements-runtime.txt"
sys.path.insert(0, str(ROOT))
from pack.orch.stages import LAYOUT_ZSTD   # noqa: E402  布局阶段钉的 zstd 版本只此一份


def say(m): print(m, flush=True)


def pins():
    return [l.split("#", 1)[0].strip() for l in PINS.read_text(encoding="utf-8").splitlines() if "==" in l.split("#", 1)[0]]


def python(rt, root, versions):
    if not (root / "bin/python3").is_file():
        raise SystemExit(f"【红】{root} 里没有 bin/python3")
    shutil.copytree(root, rt / "python", symlinks=True)
    portable_links(root, rt / "python")
    py = rt / "python/bin/python3"
    # 拷过去的那份自己起得来、prefix 认的是新位置（不可搬的安装会指回原根），钉版包版本逐个对得上
    probe = ("import sys, importlib.metadata as m; want = sys.argv[2:]; "
             "supported = sys.version_info >= (3, 12); "
             "bad = [w for w in want if m.version(w.split('==')[0]) != w.split('==')[1]] if supported else []; "
             "print('prefix', sys.prefix); print('bad', bad); print('ver', sys.version.split()[0]); "
             "print('supported', supported)")
    p = subprocess.run([str(py), "-I", "-c", probe, str(rt / "python"), *pins()], capture_output=True, text=True)
    out = dict(l.split(" ", 1) for l in p.stdout.splitlines() if " " in l)
    if p.returncode or "prefix" not in out:
        raise SystemExit(f"【红】拷进来的 Python 起不来：{(p.stdout + p.stderr).strip()[-300:]}")
    if out["supported"] == "False":
        raise SystemExit(f"【红】{root} 是 Python {out['ver']}（要 ≥ 3.12）")
    if Path(out["prefix"]).resolve() != (rt / "python").resolve():
        raise SystemExit(f"【红】{root} 不可搬：拷进来后 sys.prefix 仍是 {out['prefix']}（要按 bin/ 位置找 prefix 的安装）")
    if out.get("bad") != "[]":
        raise SystemExit(f"【红】{root} 的钉版包不符 {out.get('bad')}：按 {PINS.relative_to(ROOT)} 先装进这个 Python")
    versions["python"] = out["ver"]; versions["python_packages"] = pins()


def portable_links(src, dst):
    """copytree(symlinks=True) 原样拷来的软链逐个过：整份搬到别的目录 / 机器后，绝对链和指到根外的链都会断"""
    for base, dirs, files in os.walk(src):
        for name in dirs + files:
            link = Path(base) / name
            if not link.is_symlink():
                continue
            target, out = link.resolve(), dst / link.relative_to(src)
            if target.is_relative_to(src):
                if os.path.isabs(os.readlink(link)):
                    out.unlink()
                    out.symlink_to(os.path.relpath(target, link.parent))
                continue
            if not target.exists():
                raise SystemExit(f"【红】{link} 指向根外且目标不存在：{os.readlink(link)}")
            out.unlink()
            if target.is_dir():
                shutil.copytree(target, out)
            else:
                shutil.copy2(target, out)


def zstd(rt, given, versions):
    exe = Path(given).absolute() if given else (Path(shutil.which("zstd")) if shutil.which("zstd") else None)
    if exe is None or not exe.is_file():
        raise SystemExit(f"【红】没有 zstd 命令行（--zstd 指定，或放进 PATH）：布局阶段要 {LAYOUT_ZSTD}")
    version = subprocess.run([str(exe), "--version"], capture_output=True, text=True).stdout.strip()
    if not re.search(rf"\bv{re.escape(LAYOUT_ZSTD)}\b", version):
        raise SystemExit(f"【红】{exe} 是 {version or '读不出版本'}，布局阶段要 zstd {LAYOUT_ZSTD}（官方源码 make 出的 programs/zstd 用 --zstd 指过来）")
    candidates = [exe.parent / "LICENSE"]
    if exe.parent.name == "programs":
        candidates.append(exe.parent.parent / "LICENSE")
    license_path = next((path for path in candidates if path.is_file()), None)
    if license_path is None:
        raise SystemExit(f"【红】缺许可原文：zstd {exe}，请提供 {' 或 '.join(map(str, candidates))}")
    (rt / "zstd").mkdir()
    shutil.copy2(exe, rt / "zstd/zstd")
    shutil.copy2(license_path, rt / "zstd/LICENSE")
    versions["zstd"] = version


def licenses(rt):
    L = rt / "licenses"; L.mkdir()
    pairs = [(rt / "python/LICENSE.txt", "Python-LICENSE.txt"), (rt / "zstd/LICENSE", "Zstandard-LICENSE.txt"),
             (ROOT / "runtime/rewriter/LICENSES/capstone.txt", "capstone-LICENSE.txt"), (ROOT / "runtime/rewriter/LICENSES/lz4.txt", "lz4-LICENSE.txt")]
    py_license = next(iter(sorted((rt / "python/lib").glob("python3*/LICENSE.txt"))), None)   # 源码编的安装把许可放在 lib/python3.X/
    if not pairs[0][0].is_file() and py_license:
        pairs[0] = (py_license, "Python-LICENSE.txt")
    for src, name in pairs:
        if not src.is_file(): raise SystemExit(f"【红】缺许可原文：{src}")
        shutil.copy2(src, L / name)


def smoke(rt):
    """按启动器的起法跑一次：source s2arm_env.sh 后 PATH 上的 python3 / zstd 是随包那两份，钉版包能导入"""
    script = ('. "$S2A_UI_RUNTIME/s2arm_env.sh" && command -v python3 && command -v zstd && '
              'python3 -c "import capstone, lz4.block, numpy, PIL.Image, zstandard, ctypes, lzma, sqlite3; print(\'python ok\')"')
    p = subprocess.run(["/bin/sh", "-c", script], capture_output=True, text=True,
                       env={"PATH": "/usr/bin:/bin", "HOME": os.environ.get("HOME", "/"), "S2A_UI_RUNTIME": str(rt)})
    lines = p.stdout.splitlines()
    if p.returncode or lines[:2] != [str(rt / "python/bin/python3"), str(rt / "zstd/zstd")] or "python ok" not in lines:
        raise SystemExit(f"【红】随包运行时自检不过：{(p.stdout + p.stderr).strip()[-400:]}")
    say("  自检：python3 / zstd 取自随包 Runtime，钉版包可导入")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("target"); ap.add_argument("--python", required=True); ap.add_argument("--zstd")
    a = ap.parse_args(argv)
    rt = Path(a.target).resolve() / "Runtime"
    if rt.exists(): raise SystemExit(f"【红】{rt} 已存在，不混旧件")
    rt.mkdir(parents=True); versions = {}
    say("[运行时] python"); python(rt, Path(a.python).resolve(), versions)
    say("[运行时] zstd"); zstd(rt, a.zstd, versions)
    shutil.copy2(ENV_SCRIPT, rt / "s2arm_env.sh"); (rt / "s2arm_env.sh").chmod(0o755)
    licenses(rt)
    (rt / "versions.json").write_text(json.dumps(versions, ensure_ascii=False, indent=1) + "\n", encoding="utf-8")
    smoke(rt)
    size = sum(p.stat().st_size for p in rt.rglob("*") if p.is_file() and not p.is_symlink())
    say(f"🟢 运行时 → {rt}（{size / 2**20:.0f} MB）：{json.dumps(versions, ensure_ascii=False)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
