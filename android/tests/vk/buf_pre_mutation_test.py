#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""Prove focused Vulkan assertions reject broken large-pool preallocation."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
NVK = ROOT / "android/native/nvn"
FIXTURE = ROOT / "android/tests/vk/standalone/buf-pre.sh"

# One production condition per negative control. Test-only gates are unchanged.
MUTATIONS = {
    "unproved": (
        "if (!token) return;",
        "if (token) return;",
        "wait_for(&published, 1)",
    ),
    "duplicate-inflight": (
        "p->state != BP_ALLOCATING && p->state != BP_DISPOSING",
        "p->state != BP_DISPOSING",
        "wait_for(&waiting, 1)",
    ),
    "fore-keeps-queued": (
        'p->state = BP_SPENT;\n            bp_timeline(waited ? "fallback-after-wait"',
        'if (p->state != BP_QUEUED) p->state = BP_SPENT;\n            bp_timeline(waited ? "fallback-after-wait"',
        "atomic_load(&worker_10m) == 0",
    ),
    "wrong-scope": (
        "backend_vulkan_pre.inc",   # 作用域在跨局预建共用层核（清单头 S2A_PRE_V1\t<类>\t<设备指纹>/<title>/<content>/<modules>）
        "strcmp(head, want)",
        'strncmp(head, want, sizeof "S2A_PRE_V1\\t" - 1)',
        "atomic_load(&async_allocs) == 0",
    ),
    "disabled-still-loads": (
        '|| !*modules ||\n        !nvn_plat_flag("nvk_buf_pre", 1)',
        "|| !*modules",
        "atomic_load(&manifest_reads) == prior_reads",
    ),
    "no-total-budget": (
        "else if (!(need <= BP_LIMIT - bp_reserved)) why = \"kind_cap\";",
        "else if (0) why = \"kind_cap\";",
        "wait_for(&reservations_denied, 1)",
    ),
    "no-overlap-with-same-key": (
        "bp_cancel_locked(p);\n            ambiguous = 1;",
        "(void)p;",
        "!strstr(manifest,",
    ),
    "does-not-free-unclaimed": (
        "if (b) buf_discard(b);",
        "if (b) (void)b;",
        "atomic_load(&peak_live) == 1",
    ),
}


# 变异落在哪个文件：缺省 backend_vulkan_buf_pre.inc；四元组的第一项指定（共用层 backend_vulkan_pre.inc）
FILES = ("backend_vulkan_buf_pre.inc", "backend_vulkan_pre.inc")


# 夹具 buf-pre.sh 开头就要这两个变量（:? 直接退出）。不先查的话，缺变量时每个变异体都「退出非 0 却没有预期断言」，
# 报出来的「expected assertion absent」像真红（12-19 直接 python 调用误报过 main 红）。缺就当场说清并退 75（环境未就绪，同入口脚本）。
NEED_ENV = (("S2A_LAVAPIPE_ICD", "lavapipe ICD 文件"), ("S2A_VK_LAYER_DIR", "验证层目录（含 VkLayer_khronos_validation.json）"))


def env_missing():
    miss = []
    for name, what in NEED_ENV:
        v = os.environ.get(name, "")
        ok = v and (Path(v).is_file() if name == "S2A_LAVAPIPE_ICD" else (Path(v) / "VkLayer_khronos_validation.json").is_file())
        if not ok:
            miss.append(f"{name}（{what}）" + (f" 指向的 {v} 不存在" if v else ""))
    return miss


def main():
    miss = env_missing()
    if miss:
        print(f"环境未就绪：缺环境变量 {'、'.join(miss)}；请走门禁入口 bash tests/android_vk_extra_test.sh，不要直接 python 调本测试", flush=True)
        raise SystemExit(75)
    originals = {f: (NVK / f).read_text() for f in FILES}
    (ROOT / "build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="vk-buf-pre-mut-", dir=ROOT / "build") as directory:
        variant = Path(directory)
        backend = variant / "backend_vulkan.c"
        backend.write_bytes((NVK / backend.name).read_bytes())
        for name, spec in MUTATIONS.items():
            target, old, new, expected = spec if len(spec) == 4 else (FILES[0],) + spec
            if originals[target].count(old) != 1:
                raise SystemExit(f"{name}: production anchor drifted")
            for f in FILES:   # 两个包含文件都放进变体目录（backend_vulkan.c 先按本目录找），只改目标那份
                (variant / f).write_text(originals[f].replace(old, new) if f == target else originals[f])
            env = dict(os.environ, S2A_BUF_PRE_BACKEND=str(backend), S2A_BUF_PRE_DQ="0")
            result = subprocess.run(
                ["bash", str(FIXTURE)], cwd=ROOT, env=env,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False,
            )
            asserted = [
                line for line in result.stdout.splitlines()
                if "buf_pre assertion at" in line and expected in line
            ]
            if not result.returncode or not asserted:
                print(result.stdout)
                raise SystemExit(f"{name}: expected assertion absent: {expected}")
            print("【负对照开始】")
            print(f"RED {name}: {asserted[0]}")
            print("【负对照结束】", flush=True)
    print(f"PASS {len(MUTATIONS)} buf_pre mutation controls")


if __name__ == "__main__":
    main()
