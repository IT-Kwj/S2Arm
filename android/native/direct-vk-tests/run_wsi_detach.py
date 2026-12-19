#!/usr/bin/env python3
"""切后台 / 回前台（Vulkan 客体直连）宿主测试：真 direct_vk.c + 真 wsi_lease.c，假驱动（wsi_detach_test.c）。

编译同 run_ns2_lookup.py：宿主 cc + host-fake/ 夹具头。wsi_lease.c 用 pthread_condattr_setclock，只在 Linux / bionic 上编得过，
非 Linux 宿主退出 2 并说明「未测」，不静默当绿。设备上同一份测试由 run.py 的 wsi-detach-test 跑。
负对照：s2a_android_vk_window_revoked 换成什么都不做（改前的行为：只有客体销毁 surface 才还窗口），
同一份测试必须红在「s2a_wsi_revoke → 110」（ETIMEDOUT）那一行；
负对照 2：回前台不交还撤销期间隔离的客体块（release_deferred_guest_calls 什么都不做），必须红在「回前台后隔离区现存应回到 0」。
"""
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

if platform.system() != "Linux":
    print("未测：wsi_lease.c 只在 Linux / bionic 上编得过（当前 %s）" % platform.system())
    sys.exit(2)
root = Path(__file__).resolve().parents[3]
test_dir = Path(__file__).resolve().parent
native = root / "android/native"
cc = os.environ.get("CC", "cc")
flags = [cc, "-std=c11", "-D_GNU_SOURCE", "-O2", "-g", "-Wall", "-Wextra", "-Werror", "-pthread",
         "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
         "-I" + str(test_dir / "host-fake"), "-I" + str(test_dir / "include"),
         "-I" + str(root / "graphics/nvn/third_party/vulkan-headers/include"),
         "-I" + str(native), "-I" + str(root / "runtime/include")]


def build(test_source, binary):
    subprocess.run(flags + [str(test_source), str(native / "wsi_lease.c"), str(native / "direct_choice.c"),
                            "-ldl", "-lm", "-o", str(binary)], check=True)


with tempfile.TemporaryDirectory(prefix="s2a-wsi-detach-") as tmp:
    tmp = Path(tmp)
    binary = tmp / "wsi-detach"
    build(test_dir / "wsi_detach_test.c", binary)
    p = subprocess.run([str(binary)], timeout=60, capture_output=True, text=True)
    sys.stdout.write(p.stdout)
    if p.returncode != 0:
        sys.stderr.write(p.stderr)
        sys.exit("wsi_detach 红（退出码 %d）" % p.returncode)
    bridge = (native / "direct_vk.c").read_text()
    test = (test_dir / "wsi_detach_test.c").read_text()
    include = '#include "../direct_vk.c"'
    if test.count(include) != 1:
        raise RuntimeError("测试的 include marker 变了")

    def mutant(name, marker, inject, expect):
        """marker 变了就要改这里，不许悄悄跳过；期望红在含 expect 的第一条 FAIL。"""
        if bridge.count(marker) != 1:
            raise RuntimeError("%s 的 marker 变了：%s" % (name, marker.strip()))
        mutated_dir = tmp / name
        mutated_dir.mkdir()
        (mutated_dir / "direct_vk.c").write_text(bridge.replace(marker, marker + inject))
        (mutated_dir / "wsi_detach_test.c").write_text(test.replace(include, '#include "%s"' % (mutated_dir / "direct_vk.c")))
        # direct_vk.c 里的相对 include（direct_wsi.inc 等）按 flags 里的 -I native 找到原目录
        mbin = tmp / ("wsi-detach-" + name)
        build(mutated_dir / "wsi_detach_test.c", mbin)
        q = subprocess.run([str(mbin)], timeout=60, capture_output=True, text=True)
        fails = [x for x in q.stderr.splitlines() if x.startswith("FAIL")]
        if q.returncode == 0 or not fails or expect not in fails[0]:
            sys.stderr.write(q.stdout + q.stderr)
            sys.exit("负对照 %s 没按预期红：期望红在「%s」，实际退出码 %d" % (name, expect, q.returncode))
        return fails[0]

    # 负对照 1：撤销钩子不做事（改前行为：只有客体销毁 surface 才还窗口）→ revoke 超时
    f1 = mutant("neg-revoke", "const char *s2a_android_vk_window_revoked(void) {\n",
                "    if (1) return NULL;   /* 负对照：改前行为 */\n", "s2a_wsi_revoke → 110")
    # 负对照 2：回前台不交还撤销期间隔离的客体块（改前行为：隔离到进程退出）→ 隔离区现存不回 0
    f2 = mutant("neg-no-release", "static void release_deferred_guest_calls(void) {\n",
                "    if (1) return;   /* 负对照：改前行为 */\n", "回前台后隔离区现存应回到 0")
    print("【负对照开始】")
    print("负对照红（符合预期）：" + f1)
    print("负对照红（符合预期）：" + f2)
    print("【负对照结束】")
print("PASS wsi_detach：正跑过 + 负对照红在 revoke 超时、回前台不交还时隔离区不回 0")
