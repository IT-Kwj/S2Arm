#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁覆盖：android/native/* runtime/src/* graphics/metal/* graphics/nvn/gfx/*
# 生产代码不按墙钟算等待截止 / 时长（约 1 秒）：bash tests/wallclock_wait_lint_test.sh
# 墙钟会跳（WSL 约每 33 秒被往前校 2 秒、手机联网对时、玩家改时间）：按 CLOCK_REALTIME / gettimeofday 算的 pthread_cond_timedwait 截止时刻
#   往前跳就提前醒、往回拨就被拉长（10 秒上限可能变成几小时）。等待截止一律用单调钟：
#   runtime/include/s2a_mono_wait.h（s2a_mono_after_ns + s2a_cond_wait_mono）或 graphics/nvn/gfx/nvn/mono_wait.h（mono_now_ns + mono_cond_wait_until）。
# 期望（按规则手写）：
#   ① android/native、runtime/src、graphics（单测、第三方除外）的代码行（// 之后的注释不算）里出现 CLOCK_REALTIME / gettimeofday 的，
#      都在下面白名单里（每项写明为什么不是等待截止：取时刻写日志 / 文件名、苹果宿主分支、只换算一次的进程起点）
#   ② 反证（自动）：按旧写法造的等待截止行必报；白名单行与注释行不报
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
python3 - "$repo" <<'PY'
import pathlib, subprocess, sys
repo = pathlib.Path(sys.argv[1])
ROOTS = ["android/native", "runtime/src", "graphics"]
EXT = (".c", ".h", ".inc", ".cpp", ".m", ".mm")
TOKENS = ("CLOCK_REALTIME", "gettimeofday")
allow = {   # (文件, 行内片段)：不是等待截止时刻
    ("android/native/direct/compile_worker.c", "clock_gettime(CLOCK_REALTIME, ts);"),          # 苹果宿主分支（#else）
    ("android/native/gpu_turbo.c", "localtime_r"),                                            # 取时间写日志
    ("android/native/gpu_turbo.c", "cv_clock = CLOCK_REALTIME;"),                             # macOS 宿主分支
    ("android/native/nvn/compat/CoreFoundation/CoreFoundation.h", "clock_gettime(CLOCK_REALTIME, &t);"),   # 兼容层取当前时间
    ("android/native/nvn/mutex_timedlock.h", "CLOCK_REALTIME"),                               # 苹果适配层 mutex（POSIX timedlock 语义），生产无调用方
    ("android/native/nvn/nvn_vsync_android.c", "VS_WAIT_CLOCK CLOCK_REALTIME"),               # macOS 宿主分支
    ("graphics/metal/gal_core.m", "mach_absolute_time(); struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);"),   # 设备归档文件名里的时刻
    ("graphics/nvn/gfx/nvn/pso_archive.h", "batch-%llx-%d.metalarchive"),                     # 归档文件名里的时刻
    ("runtime/src/boot.c", "static uint64_t wall_us(void)"),                                  # 进程创建时刻只有墙钟口径，首次取起点时换算一次到单调钟
    ("runtime/src/crash_android_fatal.inc", "(void)clock_gettime(CLOCK_REALTIME, &ts);"),     # 崩溃日志报文头时刻
    ("runtime/src/diag_brk.c", "诊断延时钩子命中"),                                            # 日志时刻
    ("runtime/src/thread_wait_diag.inc", ".real=wait_diag_clock(CLOCK_REALTIME)"),            # 等待诊断记录的墙钟时刻（与单调钟并记）
}
def scan(f, text):
    out = []
    for i, line in enumerate(text.splitlines(), 1):
        code = line.split("//", 1)[0]
        if any(t in code for t in TOKENS) and not any(f == af and frag in line for af, frag in allow):
            out.append(f"{f}:{i}: {line.strip()[:140]}")
    return out
def production(f):
    return f.endswith(EXT) and "/tests/" not in f and "_test." not in f and "third_party" not in f
# ② 反证：旧写法必报，白名单 / 注释不报
neg = scan("runtime/src/x.c", "    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl); dl.tv_sec += 10;\n"
                              "    struct timeval t; gettimeofday(&t, NULL);\n"
                              "    // 按 CLOCK_REALTIME 判超时（注释）\n")
pos = scan("runtime/src/diag_brk.c", "    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); LOG(\"诊断延时钩子命中\");\n")
if len(neg) != 2 or pos:
    print(f"【红】扫描器自检不通：旧写法该报 2 行实报 {len(neg)}，白名单行该报 0 行实报 {len(pos)}"); sys.exit(1)
print("通 ② 反证：旧写法的等待截止行与 gettimeofday 行都报、白名单与注释行不报")
files = [f for f in subprocess.run(["git", "-C", str(repo), "ls-files", *ROOTS], capture_output=True, text=True, check=True).stdout.split() if production(f)]
bad = [b for f in files for b in scan(f, (repo / f).read_text(errors="replace"))]
if bad:
    print("【红】生产代码按墙钟取时（等待截止请用 runtime/include/s2a_mono_wait.h 或 graphics/nvn/gfx/nvn/mono_wait.h；不是等待的加进白名单并写明理由）：")
    print("\n".join(bad)); sys.exit(1)
print(f"通 ① {'、'.join(ROOTS)} 生产代码 {len(files)} 个文件里没有按墙钟算的等待截止（白名单 {len(allow)} 项）")
PY
