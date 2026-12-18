#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁手动：不是单测，是手动从 CI 日志重生成 fixture_times.tsv 的工具（要 gh 取日志）；表本身由 sim_shard_test.sh ⑦ 在门禁里核
"""从 android-vk CI 的 job 日志生成 fixture_times.tsv（独立夹具每档平均用时，秒），给 run.sh 按耗时装箱分片用。

用法：gh run view <run> --log | python3 android/tests/vk/fixture_times.py > android/tests/vk/fixture_times.tsv
读日志里 sim_tiers.sh 打的「夹具用时表｜<档>｜名.sh=秒 …」行，同名各档取平均（四舍五入，至少 1）。
不改用时表也照常能跑：表里没有的夹具按表内中位数算（run.sh）。
"""
import collections
import re
import sys

LINE = re.compile(r"夹具用时表｜[^｜]+｜(.*)$")


def main() -> int:
    secs = collections.defaultdict(list)
    for raw in sys.stdin:
        m = LINE.search(raw.rstrip("\n"))
        if not m:
            continue
        for kv in m.group(1).split():
            name, _, val = kv.rpartition("=")
            if name.endswith(".sh") and val.isdigit():
                secs[name[:-3]].append(int(val))
    if not secs:
        print("没读到「夹具用时表｜」行：日志不是 android-vk 模拟档的 job 日志？", file=sys.stderr)
        return 1
    print("# 独立夹具每档平均用时（秒）：android/tests/vk/fixture_times.py 从 android-vk CI 日志生成，run.sh 按它给 fixtures 分片装箱")
    for name in sorted(secs):
        v = secs[name]
        print(f"{name}\t{max(1, round(sum(v) / len(v)))}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
