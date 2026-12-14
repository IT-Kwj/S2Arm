#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build the Linux prebuilt tools that a packaged launcher uses.

  python3 launchers/linux/bundle_prepare_ios.py <目标>

Creates ``<目标>/Binaries/Prepare/`` with the same relative names that
``pack/orch/oneclick_win.py`` looks up for Windows (without ``.exe``):

  nx_unpack/nx_unpack, gamedec/gamedec, romfs/romfs_index,
  dsh_batch/dsh_batch, dsh_vklib/dsh_vklib, dsx/libdsx.so, spvc/..., rewriter/s2a-rewrite

The build needs .NET 10 SDK, clang/clang++, cmake/ninja (rewriter), and make.
It is a packaging-machine step; players only receive the result.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "translator"))
sys.path.insert(0, str(ROOT / "pack/orch"))
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "launchers/windows"))
import pool_workers
import bundle_prepare_win as win   # noqa: E402  dsh_vklib 的 .src_digest / .vkfpv 与 Windows 同一份写法


def say(message: str) -> None:
    print(message, flush=True)


def run(args, log: Path) -> None:
    log.parent.mkdir(parents=True, exist_ok=True)
    with log.open("w", encoding="utf-8") as stream:
        result = subprocess.run([str(a) for a in args], stdout=stream, stderr=subprocess.STDOUT, cwd=ROOT)
    if result.returncode:
        tail = log.read_text(encoding="utf-8", errors="replace").strip().splitlines()[-8:]
        raise SystemExit(f"error: {' '.join(str(a) for a in args)} exited {result.returncode}\n" + "\n".join(tail))


def dotnet() -> str:
    value = os.environ.get("DOTNET") or shutil.which("dotnet") or str(Path.home() / ".dotnet/dotnet")
    if not Path(value).is_file() and not shutil.which(value):
        raise SystemExit("error: .NET 10 SDK not found (DOTNET=...)")
    return value


def publish(project: str, out: Path, log: Path, aot: bool | None = True) -> None:
    # NativeAOT 单文件（-r linux-x64）。romfs_index 的 PublishAot 写在工程里、不传 -p：服务层闭包含 netstandard2.0 生成器，
    # 全局属性会波及（同 launchers/windows/bundle_prepare_win.py / launchers/macos/bundle_engine.py）。
    args = [dotnet(), "publish", str(ROOT / project), "-c", "Release", "-r", "linux-x64", "-o", str(out), "-v", "q"]
    if aot:
        args += ["-p:PublishAot=true"]
    run(args, log)


def copy_exe(stage: Path, dst: Path, name: str) -> None:
    """AOT 发布目录里只收这一个可执行文件（同 Windows 预编件）：NuGet 顺带放进来的原生库没人加载。"""
    dst.mkdir(parents=True, exist_ok=True)
    shutil.copy2(stage / name, dst / name)
    (dst / name).chmod(0o755)


def stamp(directory: Path, ident: str) -> None:
    (directory / ".src_digest").write_text(ident + "\n", encoding="utf-8")


def build_glslang(work: Path) -> Path:
    """OpenGL 款直连库离线翻译要的 glslangValidator（translator/gl_shaders.py 认 GLSLANG）：同 Windows build_cli_win.sh，
    版本与 sha256 只从 graphics/third_party/glslang/build.sh 读，官方 tag 源码包经 android/tools/fetch_source.sh 取（按 sha256 校验），只编命令行目标。"""
    text = (ROOT / "graphics/third_party/glslang/build.sh").read_text(encoding="utf-8")
    import re
    m = re.search(r"^VER=([^;\s]+); *SHA=([0-9a-f]{64})", text, re.M)
    if not m:
        raise SystemExit("error: graphics/third_party/glslang/build.sh 里读不出 VER / SHA")
    ver, sha = m.groups()
    url = f"https://github.com/KhronosGroup/glslang/archive/refs/tags/{ver}.tar.gz"
    fetch = subprocess.run(["bash", "-c", 'source "$1" && s2a_source_fetch "$2" "$3" "$4"', "_",
                            str(ROOT / "android/tools/fetch_source.sh"), f"glslang-{ver}.tar.gz", url, sha],
                           capture_output=True, text=True, cwd=ROOT)
    if fetch.returncode:
        raise SystemExit("error: 取不到 glslang 源码包：" + (fetch.stdout + fetch.stderr).strip()[-500:])
    tgz = fetch.stdout.strip().splitlines()[-1]
    shutil.rmtree(work, ignore_errors=True)
    (work / "src").mkdir(parents=True)
    subprocess.run(["tar", "-xzf", tgz, "-C", str(work / "src"), "--strip-components", "1"], check=True)
    run(["cmake", "-S", work / "src", "-B", work / "build", "-G", "Ninja" if shutil.which("ninja") else "Unix Makefiles",
         "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++", "-DBUILD_SHARED_LIBS=OFF",
         "-DENABLE_HLSL=OFF", "-DENABLE_OPT=OFF", "-DENABLE_GLSLANG_BINARIES=ON", "-DGLSLANG_TESTS=OFF", "-DBUILD_EXTERNAL=OFF",
         "-DENABLE_PCH=OFF", "-DGLSLANG_ENABLE_INSTALL=OFF"], work / "cmake.log")
    run(["cmake", "--build", work / "build", "--target", "glslang-standalone", "-j", str(pool_workers.env_jobs("J", "S2A_JOBS"))], work / "build.log")
    exe = next((p for p in (work / "build").rglob("glslangValidator") if p.is_file()), None)
    if exe is None:
        raise SystemExit("error: glslang 构建完没找到 glslangValidator")
    have = subprocess.run([str(exe), "--version"], capture_output=True, text=True).stdout.splitlines()[:1]
    if not have or not re.fullmatch(rf"Glslang Version: \d+:{re.escape(ver)}", have[0].strip()):
        raise SystemExit(f"error: 编出的 glslangValidator 版本不对：{have}")
    return exe


def bundle(target: Path) -> None:
    tools = target / "Binaries/Prepare"
    if tools.exists():
        raise SystemExit(f"error: {tools} already exists; use a fresh target")
    tools.mkdir(parents=True)
    logs = ROOT / "build/linux/prepare-logs"

    # C# tools: NativeAOT single files, same names as the Windows prebuilt tools.
    stage = ROOT / "build/linux/prepare-stage"
    shutil.rmtree(stage, ignore_errors=True)
    stage.mkdir(parents=True)
    for project, folder, name, aot in (
        ("pack/nx_unpack/nx_unpack.csproj", "nx_unpack", "nx_unpack", True),
        ("pack/gamedec/gamedec.csproj", "gamedec", "gamedec", True),
        ("services/romfs_index/romfs_index.csproj", "romfs", "romfs_index", None),
    ):
        say(f"[Prepare] {name}")
        out = stage / name
        publish(project, out, logs / (name + ".log"), aot=aot)
        exe = out / name
        if not exe.is_file():
            raise SystemExit(f"error: {name}: publish produced no native {name} (need NativeAOT)")
        copy_exe(out, tools / folder, name)

    import oneclick_win
    stamp(tools / "nx_unpack", oneclick_win.nx_unpack_id())
    stamp(tools / "gamedec", oneclick_win.gamedec_id())

    say("[Prepare] dsh_batch")
    publish("graphics/tools/direct/dsh/batch/dsh_batch.csproj", stage / "dsh_batch", logs / "dsh_batch.log")
    dsh = tools / "dsh_batch/dsh_batch"
    copy_exe(stage / "dsh_batch", tools / "dsh_batch", "dsh_batch")
    if not dsh.is_file():
        raise SystemExit("error: dsh_batch: publish produced no executable")
    import dsh_batch
    stamp(tools / "dsh_batch", dsh_batch.src_digest(str(ROOT / "graphics/tools/direct/dsh/batch/dsh_batch.csproj")))
    xfp = subprocess.run([str(tools / "dsh_batch/dsh_batch"), "--xfp"], capture_output=True, text=True, check=True).stdout.strip()
    import dmsh_chain
    want_xfp = dmsh_chain.xlate_fp()
    if xfp != want_xfp:
        raise SystemExit(f"error: prebuilt dsh_batch reports {xfp}, this tree computes {want_xfp}")
    (tools / "dsh_batch/.xfp").write_text(xfp + "\n", encoding="utf-8")

    say("[Prepare] dsx")
    dsx = tools / "dsx/libdsx.so"
    dsx.parent.mkdir()
    built = ROOT / "build/dsx/linux/libdsx.so"
    run(["make", "-s", "-j", str(pool_workers.env_jobs("J", "S2A_JOBS")), "-C", str(ROOT / "graphics/dsx"), f"ROOT={ROOT}", str(built)], logs / "dsx.log")
    shutil.copy2(built, dsx)

    say("[Prepare] dsh_vklib")
    # 安卓包同一份 AppImage 也要出（0.8.3 前是单独的 Linux 安卓目录包）：安卓直连库由 Vulkan 库工具出，缺它在出包阶段直接红。
    # 指纹用本容器里编预编件的同一份 SDK 求值（dotnet msbuild -t:VkFpPrint，不产生产物），不另引导安卓构建的钉版 SDK。
    publish("graphics/tools/direct/vklib/S2A.DshVkLib.csproj", stage / "dsh_vklib", logs / "dsh_vklib.log")
    copy_exe(stage / "dsh_vklib", tools / "dsh_vklib", "dsh_vklib")
    win.vklib_stamp(tools / "dsh_vklib", tools / "dsh_vklib/dsh_vklib", dmsh_chain.xlate_fp(), dotnet_exe=dotnet())

    say("[Prepare] spvc")
    import spvc_inproc
    spvc = tools / "spvc"
    (spvc / "cli/bin").mkdir(parents=True)
    shutil.copy2(spvc_inproc.lib_path(), spvc / spvc_inproc.LIB)
    cli = Path(spvc_inproc.cli_path())
    shutil.copy2(cli, spvc / "cli/bin" / spvc_inproc.CLI)
    shutil.copy2(cli.parent.parent / "versions.json", spvc / "cli/versions.json")
    stamp(spvc, spvc_inproc.prebuilt_id())

    say("[Prepare] rewriter")
    from pack import rewriter
    rw = tools / "rewriter"
    rw.mkdir()
    source = Path(rewriter.c_path())
    shutil.copy2(source, rw / "s2a-rewrite")
    (rw / "s2a-rewrite.source").write_text(rewriter.source_digest() + "\n", encoding="utf-8")

    say("[Prepare] devpush")
    # 装到 iPhone：签名装机用随包 plumesign（ThirdParty/Impactor），把资源包推进 App 容器用 s2a-devpush（house_arrest + AFC）。
    #   与 Windows 的 Binaries/Prepare/devpush/s2a-devpush.exe 同一个名字（tools/push_pack.py devpush_path 按平台取）
    devpush = tools / "devpush/s2a-devpush"
    devpush.parent.mkdir()
    run(["cargo", "build", "--release", "--locked", "--manifest-path", str(ROOT / "pack/devpush/Cargo.toml")], logs / "devpush.log")
    built_devpush = ROOT / "pack/devpush/target/release/s2a-devpush"
    if not built_devpush.is_file():
        raise SystemExit("error: devpush: cargo build produced no pack/devpush/target/release/s2a-devpush")
    shutil.copy2(built_devpush, devpush)
    devpush.chmod(0o755)

    say("[Prepare] codecs")
    sys.path.insert(0, str(ROOT / "graphics/widen/scan"))
    sys.path.insert(0, str(ROOT / "graphics/tools"))
    sys.path.insert(0, str(ROOT / "graphics/tools/shbake"))
    import ui_lyt, nxfmt, nxsh_extract
    (tools / "codecs").mkdir()
    ui_lyt.yaz0_pack(b"prepare encoder" * 8, b"Yaz0" + bytes(12))
    if not ui_lyt._ENC or not os.path.isfile(ui_lyt._ENC):
        raise SystemExit("error: Yaz0 encoder did not build (graphics/widen/scan/yaz0enc.c)")
    shutil.copy2(ui_lyt._ENC, tools / "codecs" / ui_lyt.yaz0enc_name())
    lib = nxfmt._compile_lib()
    if not lib:
        raise SystemExit("error: Yaz0 decoder did not build (graphics/tools/yaz0dec.c)")
    shutil.copy2(lib, tools / "codecs" / os.path.basename(lib))
    cri = nxsh_extract.cri_compile()
    shutil.copy2(cri, tools / "codecs" / os.path.basename(cri))

    say("[Prepare] astc / glsl-es")
    from pack import astc_pack
    import gl_shaders
    (tools / "astc").mkdir()
    shutil.copy2(astc_pack.build_tool(str(stage / "astc")), tools / "astc" / astc_pack.lib_name())
    shutil.copy2(gl_shaders.es_tool(), tools / "codecs" / gl_shaders.es_name())

    say("[Prepare] glslang")
    (tools / "glslang").mkdir()
    shutil.copy2(build_glslang(stage / "glslang"), tools / "glslang/glslangValidator")
    (tools / "glslang/glslangValidator").chmod(0o755)

    files = {p.relative_to(tools).as_posix(): [p.stat().st_size, hashlib.sha256(p.read_bytes()).hexdigest()]
             for p in sorted(tools.rglob("*")) if p.is_file() and p.name != "prepare.json"}
    (tools / "prepare.json").write_text(json.dumps({"schema": 1, "source": "linux", "files": files}, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    say(f"[Prepare] 🟢 {len(files)} 个文件 → {tools}")


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("target", type=Path)
    args = parser.parse_args(argv)
    bundle(args.target.resolve())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
