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
        "strcmp(line, header)",
        'strncmp(line, header, sizeof "S2A_BUF_PRE_V1\\t" - 1)',
        "atomic_load(&async_allocs) == 0",
    ),
    "disabled-still-loads": (
        '|| !*modules ||\n        !nvn_plat_flag("nvk_buf_pre", 1)',
        "|| !*modules",
        "atomic_load(&manifest_reads) == prior_reads",
    ),
    "no-total-budget": (
        "need <= BP_LIMIT - bp_reserved && memory.available_bytes",
        "memory.available_bytes",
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


def main():
    original = (NVK / "backend_vulkan_buf_pre.inc").read_text()
    (ROOT / "build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="vk-buf-pre-mut-", dir=ROOT / "build") as directory:
        variant = Path(directory)
        backend = variant / "backend_vulkan.c"
        backend.write_bytes((NVK / backend.name).read_bytes())
        for name, (old, new, expected) in MUTATIONS.items():
            if original.count(old) != 1:
                raise SystemExit(f"{name}: production anchor drifted")
            (variant / "backend_vulkan_buf_pre.inc").write_text(original.replace(old, new))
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
