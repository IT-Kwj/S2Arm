#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁手动：ABBA 计时需要显式指定对照提交并在空闲宿主上运行。用 python3 graphics/nvn/tests/draw_plan_bench.py <base> --rounds 11
"""Compare the working replay core with a local revision using paired ABBA runs."""
import argparse
import math
from pathlib import Path
from statistics import median
import subprocess
import tempfile

from draw_prep_mutation_test import replay_sources
from rp_rec_mutation_test import FLAGS, REPO, WEAK


def build(dst, rev):
    includes, sources = replay_sources(dst, rev, "draw_plan_bench.c")
    exe = dst / "bench"
    subprocess.run(["cc", *includes, *FLAGS, "-O3", "-Werror", *sources, *WEAK, "-lm", "-pthread", "-o", exe],
                   cwd=REPO, check=True)
    return exe


def measure(exe, shape):
    out = subprocess.check_output([exe, *map(str, shape)], text=True, timeout=30)
    return median(map(float, out.splitlines()))


def summary(values):
    return f"{median(values):.1f}/{sorted(values)[math.ceil(.95 * len(values)) - 1]:.1f}"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("base", help="local base commit")
    ap.add_argument("--rounds", type=int, default=11)
    args = ap.parse_args()
    if args.rounds < 1:
        ap.error("--rounds must be positive")
    with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
        old, new = build(Path(a), args.base), build(Path(b), None)
        print("entries/stage streams same alternate_vb | A p50/p95 | B p50/p95 | paired A-B p50/p95 (ns/draw)")
        for shape in [(0, 0, 1, 0), (4, 1, 1, 0), (12, 4, 1, 0), (12, 4, 1, 1), (12, 4, 0, 0), (16, 16, 1, 0)]:
            baseline, candidate, delta = [], [], []
            for _ in range(args.rounds):
                x, y, z, w = [measure(exe, shape) for exe in (old, new, new, old)]
                baseline.extend((x, w))
                candidate.extend((y, z))
                delta.extend((x - y, w - z))
            print(*shape, summary(baseline), summary(candidate), summary(delta), flush=True)


if __name__ == "__main__":
    main()
