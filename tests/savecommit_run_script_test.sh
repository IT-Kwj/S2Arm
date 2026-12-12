#!/bin/bash
# savecommit 探针 APK 真机脚本（android/cs/savecommit/tests/apk/run.sh）的离线结果校验：假 adb 喂 16 种回读，
#   核 run.sh 的计数守卫 / 终态守卫，含两处反证（去掉守卫会误收 20/21、误收 Java 异常；反证输出的起止标记在 run_script_test.py 里）。不碰设备，约 1 秒。
# 12-09 接线（「门禁手动」逐个复核）：原文件头标「门禁手动」，但整份就是离线的，门禁从没跑过它。
# 门禁输入：android/cs/savecommit/tests/apk/run.sh android/cs/savecommit/tests/apk/unit/run_script_test.py tests/savecommit_run_script_test.sh
set -u; H=$(cd "$(dirname "$0")/.." && pwd)
exec python3 "$H/android/cs/savecommit/tests/apk/unit/run_script_test.py"
