#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Assemble a Linux launcher directory (and optionally an AppImage).

  python3 launchers/linux/bundle_ios.py <目标> \
      --launcher <dotnet publish 输出目录> \
      --runtime <Runtime 目录> \
      --shell <预编壳目录> \
      --fonts <7 份 .bfttf 目录> \
      --prepare <Binaries/Prepare 目录> \
      --darling <Darling standalone 安装前缀（bin/darling-run + libexec/darling + 可选 proot）> \
      [--tzdata <output 目录>] [--appimage <输出.AppImage>]

The target must not exist.  ``--launcher`` contains S2Arm plus Avalonia's
native libraries; ``--shell`` is the same prebuilt iOS shell used by the Mac
and Windows launchers.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "launchers/macos"))
sys.path.insert(0, str(ROOT / "launchers/windows"))


def say(message: str) -> None:
    print(message, flush=True)


def copy_tree(source: Path, target: Path) -> None:
    if target.exists():
        shutil.rmtree(target)
    shutil.copytree(source, target, symlinks=True)


def copy_into(source: Path, target: Path, skip: tuple[str, ...] = ()) -> None:
    target.mkdir(parents=True, exist_ok=True)
    for item in source.iterdir():
        if item.suffix in skip:
            continue
        destination = target / item.name
        if destination.exists():
            shutil.rmtree(destination) if destination.is_dir() else destination.unlink()
        shutil.copytree(item, destination, symlinks=True) if item.is_dir() else shutil.copy2(item, destination)


def _launcher_icon(target: Path) -> None:
    """桌面 / 任务栏图标：AppImage 规范认根目录 .DirIcon，桌面菜单认 hicolor 里的 s2arm.png；.desktop 的 Icon=s2arm 与
    StartupWMClass=S2Arm 对上窗口的 WM_CLASS（Avalonia 用程序集名）。原先只有根目录一张 S2Arm.png，AppImageLauncher 报
    「No icons found at usr/share/icons」、装进菜单后是通用图标（12-07 玩家反馈）。"""
    source = ROOT / "launchers/macos/Branding/AppIcon-macOS-1024.png"   # 透明圆角版：Linux 桌面不给图标套形状
    if not source.is_file():
        return
    data = source.read_bytes()
    (target / "S2Arm.png").write_bytes(data)
    (target / ".DirIcon").write_bytes(data)
    # 多种尺寸：AppImageLauncher 只导出它找得到的那一档，菜单 / Dock 取 16–256，只放 1024 有些桌面会当没有图标
    for size in (16, 32, 48, 64, 128, 256, 512, 1024):
        icons = target / f"usr/share/icons/hicolor/{size}x{size}/apps"
        icons.mkdir(parents=True, exist_ok=True)
        out = icons / "s2arm.png"
        if size == 1024:
            out.write_bytes(data)
            continue
        made = False
        for tool, args in (
            ("convert", [str(source), "-resize", f"{size}x{size}", str(out)]),
            ("magick", [str(source), "-resize", f"{size}x{size}", str(out)]),
            ("ffmpeg", ["-v", "error", "-y", "-i", str(source), "-vf", f"scale={size}:{size}", "-frames:v", "1", str(out)]),
        ):
            if shutil.which(tool) and subprocess.run([tool, *args], capture_output=True).returncode == 0 and out.is_file():
                made = True
                break
        if not made:   # 构建机没有缩放工具：放 1024 那份，桌面自己缩
            out.write_bytes(data)
    (target / "S2Arm.desktop").write_text(
        "[Desktop Entry]\nType=Application\nName=S2Arm\nComment=S2Arm (Linux x86_64)\nExec=S2Arm\nIcon=s2arm\nTerminal=false\n"
        "Categories=Utility;\nStartupWMClass=S2Arm\n", encoding="utf-8")


def shell_id(shell: Path) -> str:
    return json.loads((shell / "manifest.json").read_text(encoding="utf-8"))["details"]["shellId"]


def check_shells(shell: Path, tv_shell: Path | None = None) -> None:
    """壳编号须等于本引擎按提交算的壳号（engine.json 的 shellId 同源；同 launchers/windows/bundle_win.py check_shells）"""
    sys.path.insert(0, str(ROOT))
    from pack.shell import manifest as shell_manifest
    want = shell_manifest.current_id()
    if not (shell / "manifest.json").is_file() or shell_id(shell) != want:
        raise SystemExit(f"【红】预编壳 {shell} 不是本引擎的壳 {want}（Mac 上 pack/shell_build.sh 按同一提交出）")
    if tv_shell:
        want_tv = shell_manifest.current_id("tvos")
        if shell_id(tv_shell) != want_tv:
            raise SystemExit(f"【红】Apple TV 预编壳 {tv_shell} 不是本引擎的 tvOS 壳 {want_tv}（Mac 上 S2A_APPLE_OS=tvos pack/shell_build.sh 按同一提交出）")


def snapshot_engine(engine: Path) -> int:
    """仓库输入 → 引擎快照（同 Windows bundle_win.snapshot：复制 + 全新单提交 Git 库，供 seal_snapshot 算 git 对象号）。
    没有 .git 时出包「资源准备」阶段跑 git rev-parse HEAD 会直接 rc=1（12-07 01008F6008C5E000实测）。"""
    import bundle_engine
    engine.mkdir(parents=True)
    n = 0
    for rel in bundle_engine.snapshot_files(ROOT):
        src = ROOT / rel
        if src.is_symlink():
            raise SystemExit("error: 引擎源码里有符号链接，要先显式展开：" + str(rel))
        if not src.is_file():
            continue
        (engine / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, engine / rel)
        n += 1
    env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", GIT_AUTHOR_NAME="S2Arm", GIT_AUTHOR_EMAIL="bundle@localhost",
               GIT_COMMITTER_NAME="S2Arm", GIT_COMMITTER_EMAIL="bundle@localhost")
    for git_args in (["init", "-q", "--template="], ["config", "gc.auto", "0"], ["config", "maintenance.auto", "false"], ["config", "core.autocrlf", "false"],
                     ["add", "--force", "--all"],
                     ["-c", "commit.gpgsign=false", "-c", "core.hooksPath=" + os.devnull, "commit", "-qm", "Bundled S2Arm engine inputs"],
                     ["-c", "gc.autoDetach=false", "gc", "--prune=now"]):
        subprocess.run(["git", "-C", str(engine), *git_args], env=env, check=True)
    return n


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("target", type=Path)
    parser.add_argument("--launcher", type=Path, required=True)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--shell", type=Path, required=True)
    parser.add_argument("--fonts", type=Path, required=True)
    parser.add_argument("--prepare", type=Path, required=True)
    parser.add_argument("--darling", type=Path, required=True)
    parser.add_argument("--tzdata", type=Path)
    parser.add_argument("--ipsw", type=Path, help="ipsw 二进制（一键下载 Apple 工具链用）")
    parser.add_argument("--sevenzip", type=Path, help="7z / 7zz 二进制")
    parser.add_argument("--tools", type=Path, help="ipsw / 7z 所在目录（build_portable.sh 产出，含 licenses/）：一键下载 Metal Toolchain 用")
    parser.add_argument("--impactor", type=Path, help="ThirdParty/Impactor 目录（只用其中的 plumesign-linux-x86_64；Impactor 的 AppImage 不随包）")
    parser.add_argument("--zstd", type=Path, help="静态 zstd 1.5.7（launchers/linux/build_portable.sh 产出）：换掉 Runtime/zstd/zstd，老发行版不再依赖宿主 glibc")
    parser.add_argument("--ca", type=Path, help="Mozilla CA 证书包（build_portable.sh 产出）：系统没装 ca-certificates 时给 SSL_CERT_FILE 兜底")
    parser.add_argument("--usbmuxd", type=Path, help="随包 usbmuxd 目录（build_portable.sh 产出：bin/ lib/ 99-s2arm-usbmuxd.rules）：系统没有设备服务时由启动器起在私有 socket")
    parser.add_argument("--appimage-runtime", type=Path, help="静态 AppImage type2 runtime（AppImage/type2-runtime）：自带 FUSE，不要求宿主 libfuse2")
    parser.add_argument("--appimage", type=Path)
    args = parser.parse_args(argv)
    tv_shell = args.shell.resolve().parent / "Shell-tvOS"
    check_shells(args.shell, tv_shell if (tv_shell / "manifest.json").is_file() else None)
    target = args.target.resolve()
    if target.exists():
        raise SystemExit(f"error: {target} already exists")
    target.mkdir(parents=True)

    say("[bundle] 启动器")
    copy_into(args.launcher.resolve(), target, skip=(".dbg", ".pdb"))
    # 版本号（启动器 /help、覆盖更新都读 <安装目录>/version.txt）：与 build_portable.sh 编进启动器的、workflow 给 AppImage 起名的
    #   同一个口径——全部 v* tag 里版本最大的（发版 tag 不一定在 main 的祖先链上，git describe 会取到旧版）
    tags = subprocess.check_output(["git", "-C", str(ROOT), "tag", "--list", "v*", "--sort=-v:refname"], text=True).split()
    tag = tags[0] if tags else ""
    match = re.fullmatch(r"v?(\d+\.\d+\.\d+(?:-[0-9A-Za-z]+(?:\.[0-9A-Za-z]+)*)?)", tag)
    if not match:
        raise SystemExit(f"【红】最近的 tag {tag} 不是 vX.Y.Z（或测试版 vX.Y.Z-test.N），发版前要先打 tag")
    (target / "version.txt").write_text(match[1] + "\n", encoding="ascii")
    for shared in target.glob("*.so"):
        shared.chmod(shared.stat().st_mode | 0o111)
    for name in ("S2Arm",):
        if not (target / name).is_file():
            raise SystemExit(f"error: {target} has no {name} (dotnet publish output)")

    _launcher_icon(target)
    runtime_license = ROOT / "launchers/linux/third_party/appimage-runtime/LICENSE"
    if runtime_license.is_file():
        (target / "licenses").mkdir(exist_ok=True)
        shutil.copy2(runtime_license, target / "licenses/LICENSE-AppImage-type2-runtime-MIT.txt")

    say("[bundle] Engine 快照")
    import bundle_engine
    engine = target / "Engine"
    snapshot_engine(engine)
    copy_tree(args.prepare.resolve(), engine / "Binaries/Prepare")
    if args.tzdata:
        copy_tree(args.tzdata.resolve(), engine / "Binaries/Prepare/Tzdata/output")
    # 开发者证书签名工具（同 Mac / Windows：官方发布件，版本 / SHA-256 钉在 pack/jobs/devcert.py，不符拒打；#3161）
    sys.path.insert(0, str(ROOT / "pack/jobs"))
    import devcert
    say(f"[bundle] rcodesign ← {devcert.fetch_rcodesign(engine / 'Binaries/Prepare/rcodesign', 'linux')}")
    # 同一份 AppImage 也出安卓包（0.8.3 前安卓出包是单独的 Linux 目录包）：给了 S2A_ANDROID_ENGINE_DIR 时，
    #   引擎快照按 bundle_engine.inputs() 收 android/，这里再把同版通用安卓 App 的编译器身份放进 Binaries/Android/engine/。
    if bundle_engine.bundle_android_engine(engine):
        say("[bundle] 安卓通用 App 编译器身份 → Engine/Binaries/Android/engine/identity.json")

    say("[bundle] Runtime / Shell / Fonts")
    copy_tree(args.runtime.resolve(), target / "Runtime")
    if args.zstd:
        zstd = target / "Runtime/zstd/zstd"
        zstd.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(args.zstd.resolve(), zstd)
        zstd.chmod(0o755)
        say(f"[bundle] zstd ← {args.zstd}")
    if args.ca:
        ca = target / "Runtime/ca/cacert.pem"
        ca.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(args.ca.resolve(), ca)
        say(f"[bundle] CA 证书包 ← {args.ca}")
    copy_tree(args.shell.resolve(), target / "Shell")
    copy_tree(args.fonts.resolve(), target / "Fonts")
    if args.usbmuxd:
        copy_tree(args.usbmuxd.resolve(), target / "ThirdParty/usbmuxd")
        say(f"[bundle] usbmuxd ← {args.usbmuxd}")
    if args.impactor:
        # Linux 不随包 Impactor 的 AppImage：登录、签名都走 plumesign 命令行（pack/jobs/apple_login.py 的 appleLogin 作业、
        #   pack/orch/install_win.py 的 sign --apple-id），启动器不再单开一个 GUI 窗口。只收 plumesign + 许可，
        #   plumesign 由 build_portable.sh 在同一个低 glibc 容器里从钉住的源码（Impactor 树 + 补丁）现编、编出来就用：
        #   来源靠钉源码保证，不钉二进制摘要（自编不可重复，钉摘要只会拦下能用的工具）；摘要照记进日志
        import hashlib
        sys.path.insert(0, str(ROOT / "pack/jobs"))
        import impactor
        d = target / "ThirdParty/Impactor"
        d.mkdir(parents=True, exist_ok=True)
        src = args.impactor.resolve() / impactor.PLUMESIGN_LINUX
        if not src.is_file():
            raise SystemExit(f"error: {args.impactor} has no {impactor.PLUMESIGN_LINUX}")
        say(f"[bundle] plumesign ← {src}（SHA-256 {hashlib.sha256(src.read_bytes()).hexdigest()}）")
        shutil.copy2(src, d / impactor.PLUMESIGN_LINUX)
        (d / impactor.PLUMESIGN_LINUX).chmod(0o755)
        for lic in ("LICENSE-Impactor-MIT.txt", "LICENSE-apple-codesign-MPL-2.0.txt"):
            p = ROOT / "launchers/windows/third_party/impactor" / lic
            if p.is_file():
                shutil.copy2(p, d / lic)
    if args.ipsw or args.sevenzip or args.tools:
        tools = target / "Runtime/tools"
        tools.mkdir(parents=True, exist_ok=True)
        pairs = [(args.ipsw, "ipsw"), (args.sevenzip, "7z")]
        if args.tools:
            pairs += [(args.tools / "ipsw", "ipsw"), (args.tools / "7z", "7z")]
            if (args.tools / "licenses").is_dir():
                copy_tree(args.tools / "licenses", tools / "licenses")
        for source, name in pairs:
            if source:
                shutil.copy2(source.resolve(), tools / name)
                (tools / name).chmod(0o755)

    say("[bundle] Darling")
    darling = target / "darling"
    darling.mkdir()
    source_root = args.darling / "root"
    if not source_root.is_dir():
        source_root = args.darling / "libexec/darling"
    for item in args.darling.iterdir():
        if item in (args.darling / "root", args.darling / "libexec"):
            continue
        destination = darling / item.name
        shutil.copytree(item, destination, symlinks=True) if item.is_dir() else shutil.copy2(item, destination)
    if source_root.is_dir():
        # Darling 自己的布局：<安装前缀>/libexec/darling 是基础系统。
        destination = darling / "libexec/darling"
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(source_root, destination, symlinks=True)
    else:
        raise SystemExit(f"error: {args.darling} has no root/ or libexec/darling")
    if not (darling / "bin/darling-run").is_file():
        raise SystemExit(f"error: {args.darling} has no bin/darling-run (Darling standalone launcher)")
    if not (darling / "proot").is_file():
        say("[bundle] 🟡 没有 proot：AppImage 每次挂载点不同会让 Darling 前缀失效，建议随包带 proot")
    # The guest home may hold ~/.cache/clang/ModuleCache from a build-machine test run; never ship it.
    guest_home = darling / "libexec/darling/home"
    if guest_home.is_dir():
        for cache in list(guest_home.glob("*/.cache")) + list(guest_home.glob(".cache")):
            shutil.rmtree(cache, ignore_errors=True)
            say(f"[bundle] 清掉构建机的 Darling 缓存：{cache.relative_to(darling)}")
        for entry in guest_home.iterdir():
            if entry.is_dir():
                shutil.rmtree(entry, ignore_errors=True)
            else:
                entry.unlink(missing_ok=True)
        guest_home.chmod(0o755)
    # Container-mode `darling` is setuid; AppImages mount nosuid and S2Arm only uses darling-run.
    setuid = darling / "bin/darling"
    if setuid.exists():
        setuid.unlink()

    say("[bundle] 封存引擎快照（engine.json：逐文件大小 + sha256 与快照字段；出包各阶段按它取 git 对象号）")
    bundle_engine.seal_snapshot(engine, bundle_engine.source_fingerprint(ROOT))

    apprun = target / "AppRun"
    # 界面进程不 source s2arm_env.sh：那里的 LC_ALL=C.UTF-8 会让中文系统首启变英文界面，随包 python 的 PATH 也会漏给界面拉起的外部程序；
    #   作业照旧各自 source（EnvironmentProbe / 作业进程），界面只要知道 Runtime 在哪、能找到一键下载用的 ipsw / 7z
    apprun.write_text('#!/bin/sh\nHERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)\nexport S2A_APPIMAGE_DIR="$HERE"\nexport S2A_UI_RUNTIME="$HERE/Runtime"\n'
                      'export PATH="$HERE/Runtime/tools:$PATH"\nexec "$HERE/S2Arm" "$@"\n', encoding="utf-8")
    apprun.chmod(0o755)

    check_rcodesign(target)
    if args.appimage:
        _appimage(target, args.appimage, args.appimage_runtime)
    say(f"[bundle] 🟢 {target}")
    return 0


def check_rcodesign(target: Path) -> None:
    """封包前核签名工具在不在包里：缺了玩家导不了开发者证书，0.8.0 / 0.8.1 就这样漏了两版没人发现（#3161）"""
    d = target / "Engine/Binaries/Prepare/rcodesign"
    exe, lic = d / "rcodesign", d / "LICENSE-apple-codesign-MPL-2.0.txt"
    if not exe.is_file() or not os.access(exe, os.X_OK) or not lic.is_file():
        raise SystemExit(f"【红】包里缺签名工具 rcodesign 或它的许可（{d}）：玩家导入不了开发者证书，拒打")


def _appimage(target: Path, output: Path, runtime: Path | None = None) -> None:
    tool = shutil.which("appimagetool") or shutil.which("appimagetool-x86_64.AppImage")
    if not tool:
        say("[bundle] 🟡 没有 appimagetool：只生成了目录，可用 appimagetool 再打包")
        return
    _launcher_icon(target)
    env = dict(os.environ, ARCH="x86_64")
    cmd = [tool]
    if runtime:
        cmd += ["--runtime-file", str(runtime.resolve())]
    cmd += [str(target), str(output)]
    subprocess.run(cmd, check=True, env=env)


if __name__ == "__main__":
    raise SystemExit(main())
