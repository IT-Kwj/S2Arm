#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁手动：不是单测，是手动从 CI 日志重生成 fixture_times.tsv 的工具（要 gh 取日志）；表本身由 sim_shard_test.sh ⑦ 在门禁里核
"""从 android-vk CI 的 job 日志生成 fixture_times.tsv（独立夹具用时，秒），给 run.sh 按耗时装箱分片用。

用法：gh run view <run> --log | python3 android/tests/vk/fixture_times.py > android/tests/vk/fixture_times.tsv
读日志里 sim_tiers.sh 打的「夹具用时表｜<档>｜名.sh=秒 …」行，出两列：
  第 2 列 = 各模拟档平均（模拟档设 S2A_SIM_TIER，最重几个夹具跳过自带反证段；CI 模拟档装箱用）；
  第 3 列 = 基线档（不设 S2A_SIM_TIER，反证段照跑；门禁、单跑与基线同条件，装箱用这列）。
  12-22 前只出一列各档平均：基线一档 248 秒摊进十几个模拟档成 34 秒，门禁按它装箱，一片实跑 400–1000 秒被掐。
  只在一边出现的夹具，缺的那列取另一列。四舍五入，至少 1。
不改用时表也照常能跑：表里没有的夹具按表内该列中位数算（run.sh）。
"""
import collections
import re
import sys

LINE = re.compile(r"夹具用时表｜([^｜]+)｜(.*)$")
BASELINE = "基线"


def main() -> int:
    sim = collections.defaultdict(list)
    base = collections.defaultdict(list)
    for raw in sys.stdin:
        m = LINE.search(raw.rstrip("\n"))
        if not m:
            continue
        into = base if m.group(1) == BASELINE else sim
        for kv in m.group(2).split():
            name, _, val = kv.rpartition("=")
            if name.endswith(".sh") and val.isdigit():
                into[name[:-3]].append(int(val))
    if not sim and not base:
        print("没读到「夹具用时表｜」行：日志不是 android-vk 模拟档的 job 日志？", file=sys.stderr)
        return 1
    print("# 独立夹具用时（秒）：android/tests/vk/fixture_times.py 从 android-vk CI 日志生成，run.sh 按它给 fixtures 分片装箱")
    print("# 列：夹具名、模拟档平均（设 S2A_SIM_TIER 时用）、基线（门禁 / 单跑 / 基线档用，反证段照跑）")
    for name in sorted(set(sim) | set(base)):
        s_avg = max(1, round(sum(sim[name]) / len(sim[name]))) if sim[name] else None
        b_avg = max(1, round(sum(base[name]) / len(base[name]))) if base[name] else None
        print(f"{name}\t{s_avg if s_avg is not None else b_avg}\t{b_avg if b_avg is not None else s_avg}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
