#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Use the production backend with Vulkan driver stubs and forced concurrent misses."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "android/native/nvn/backend_vulkan.c"
TEST = Path(__file__).with_suffix(".c")
INCS = ("build/c883-ndk", "android/tests/vkhost", "android/tests/hostvk", "android/native/nvn",
        "android/native/direct", "android/native", "graphics/nvn/gfx/nvn",
        "graphics/nvn/gfx/nvn/include", "graphics/nvn/gfx/tex", "graphics/nvn/replay", "runtime/include")

# 只改临时副本。断言要命中具体原因，编译错误、超时或崩溃不能代替负控。
MUTANTS = (
    ("color", "memcpy(k.cfmt, d->cfmt, sizeof k.cfmt);", "memset(k.cfmt, 0, sizeof k.cfmt);", "color slot holes"),
    ("stencil", ".dsfmt = d->dfmt ? d->dfmt : d->sfmt,", ".dsfmt = d->dfmt,", "stencil only distinct from absent"),
    ("samples", ".samples = d->samples > 1 ? d->samples : 1,", ".samples = 1,", "sample count"),
    ("overlap", ".overlap = (uint32_t)g.pass_overlap,", ".overlap = 0,", "pass overlap"),
    ("borrow", "if (p->pipe) vkDestroyPipeline(g.d, p->pipe, NULL);",
     "if (p->pass) vkDestroyRenderPass(g.d, p->pass, NULL);", "discarded probe only borrowed the pass"),
    ("pass race", "    hit = pipe_pass_find_locked(slot, &k);", "    hit = VK_NULL_HANDLE;", "one render pass winner"),
    ("dsl race", "    hit = dlay_find_locked(h, nb, k);", "    hit = NULL;", "one descriptor layout winner"),
    ("layout race", "    hit = playout_find_locked(h, flags, nset, dsl, npr, spr);", "    hit = NULL;", "one pipeline layout winner"),
    ("drain", "dq_raw_destroy_render_pass(g.d, e->pass, NULL);", "vkDestroyRenderPass(g.d, e->pass, NULL);",
     "unpublished losers never drain DQ"),
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--san", choices=("thread", "address,undefined", "leak"))
    parser.add_argument("--mutations", action="store_true")
    args = parser.parse_args()
    flags = [os.environ.get("CC", "cc"), "-std=c11", "-D_DEFAULT_SOURCE", "-O1", "-g", "-pthread",
             "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-fno-omit-frame-pointer",
             "-ffunction-sections", "-fdata-sections", "-DS2A_ANDROID_VK_BACKEND_NVN_VK=1",
             *("-I" + str(ROOT / x) for x in INCS),
             "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"]
    if args.san:
        flags.append("-fsanitize=" + args.san)
    if sys.platform == "darwin" and not (ROOT / "build/c883-ndk/vulkan/vulkan_core.h").exists():
        headers = subprocess.check_output([
            "bash", "-c", '. android/tools/ndk_toolchain.sh; ndk=$(s2a_ndk_resolve) && '
            'tag=$(s2a_ndk_prebuilt_tag "$ndk") && printf "%s" "$ndk/toolchains/llvm/prebuilt/$tag/sysroot/usr/include"'],
            cwd=ROOT, text=True)
        flags.extend(["-idirafter", headers])
    if args.san == "address,undefined" and sys.platform == "linux":
        # GCC ASan 保留未用的图像/缓冲表，先让 LTO 裁掉本夹具未链接的驱动路径。
        if "clang" not in subprocess.check_output([flags[0], "--version"], text=True):
            flags.extend(["-flto", "-fwhole-program"])
    with tempfile.TemporaryDirectory(prefix="pipe_rp_cache_") as tmp:
        binary = Path(tmp) / "test"

        def build():
            subprocess.run([flags[0], "-I" + tmp, *flags[1:], TEST, "-lm", "-o", binary], cwd=ROOT, check=True)

        build()
        subprocess.run([binary], cwd=ROOT, check=True, timeout=30)
        if not args.mutations:
            return
        src = SOURCE.read_text()
        print("【负对照开始】", flush=True)
        for name, old, new, expected in MUTANTS:
            if src.count(old) != 1:
                raise SystemExit(f"{name}: expected unique mutation anchor")
            (Path(tmp) / SOURCE.name).write_text(src.replace(old, new))
            build()
            result = subprocess.run([binary], text=True, stdout=subprocess.PIPE, timeout=30, cwd=ROOT)
            if result.returncode != 1 or "FAIL: " + expected not in result.stdout.splitlines():
                raise SystemExit(f"{name}: expected {expected}, rc={result.returncode}\n{result.stdout}")
            print(f"{name} → {expected}", flush=True)
        print("【负对照结束】")


if __name__ == "__main__":
    main()
