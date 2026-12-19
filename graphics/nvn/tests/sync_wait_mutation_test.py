#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""逐个撤掉 SyncWait 的守卫。必须编过、正常退出 1，且命中指定行为断言。"""
import pathlib
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[3] / "tools"))
import cc_cache  # noqa: E402

EXEC = "graphics/nvn/replay/rp_exec.c"
CASES = (
    ("上一帧超时仍放行", "if ((term = lag6_wait_until(prev, t0, timeout_ns)) <= 0) goto unsatisfied;",
     "(void)lag6_wait_until(prev, t0, timeout_ns);", "budget", "g_wait_calls == 1 && g_wait_target[0] == prev"),
    ("事件超时仍放行", "if ((term = lag6_wait_until(fxw, t0, timeout_ns)) <= 0) goto unsatisfied;",
     "(void)lag6_wait_until(fxw, t0, timeout_ns);", "budget", "!early || ev == 123"),
    ("线性回写固定等两秒", "return lag6_wait_until(wait, start, timeout_ns);",
     "(void)timeout_ns; return lag6_wait_until(wait, start, 2000000000ull);", "lrw", "!g_wait_budget[0]"),
    ("每次重新给足预算", "wait_left(start, timeout_ns)", "((void)start, timeout_ns)",
     "budget", "g_wait_budget[1] == 400"),
    ("先发布再执行回调", "if (s->executed) publish_done(s->fence);", "",
     "gland0", "!rp_fence_done(f)"),
    ("漏记延迟回调", "s->n || s->noe || s->ngw || s->ncb)) {", "s->n || s->noe || s->ngw)) {",
     "gland1", "!nvn_be_wait(f, 0)"),
    ("Finish 遗漏纯回调提交", "s->ngw || s->ncb)) g_effect_fence", "s->ngw)) g_effect_fence",
     "gland1", "nvn_be_finish_publish() == f"),
    ("旁路完成越过回写缺口", "if (!bad || f < bad) publish_done(f);", "(void)bad; publish_done(f);",
     "missing", "!rp_fence_done(bad) && !rp_fence_done(side)"),
    ("延迟回调未进副作用环", "s->noe || s->ncb ? EFX_FX", "s->noe ? EFX_FX",
     "gland6", "!nvn_be_wait(f, 0)"),
    ("失败冒充成功", "if (ok) return 1;", "if (ok || r.code == NVN_GPU_E_FAILED) return 1;",
     "failed0", "nvn_be_wait(f, UINT64_MAX) == -1"),
    ("终态失败报成超时", "return term < 0 || wait_failed(fence) ? -1 : 0;", "return 0;",
     "failed6", "nvn_be_wait(f, 0) == -1"),
    ("失败也推进完成值", "s->executed = executed;", "s->executed = 1;",
     "failed6", "!rp_fence_done(f) && nvn_be_wait(f, 0) == -1"),
    ("完成值倒退", "while (done < fence && !__atomic_compare_exchange_n", "while (!__atomic_compare_exchange_n",
     "budget", "rp_fence_done(last)"),
    ("帧中跳过回写保护", "(term = lrw_release(done, fence, t0, timeout_ns)) <= 0 || wait_failed(fence)", "wait_failed(fence)",
     "budget", "!nvn_be_wait(mid, 0)"),
    ("只读提交忽略失败", "(term = lrw_release(prev, fence, t0, timeout_ns)) <= 0 || wait_failed(fence)",
     "(term = lrw_release(prev, fence, t0, timeout_ns)) <= 0", "budget", "nvn_be_wait(g_fake_failed, 0) == -1"),
    ("发布前解除页保护", "if (s->executed) publish_done(s->fence);\n    if (s->fence) lrw_land(s->fence);",
     "if (s->fence) lrw_land(s->fence);\n    if (s->executed) publish_done(s->fence);",
     "defer", "g_defer_callback && rp_fence_done(f)"),
    ("失败未清除读保护", "if (s->fence) lrw_land(s->fence);", "if (s->executed) lrw_land(s->fence);",
     "failed6", "g_last_land == f"),
    ("旧帧重复翻镜像", "cur > g_lag6_flip_fence", "cur != g_lag6_flip_fence",
     "budget", "rp_buf_epoch() == before + 1"),
)


def main(compiler):
    if compiler.count(EXEC) != 1:
        raise ValueError("编译命令必须恰含一份 rp_exec.c")
    source = pathlib.Path(EXEC).read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="sync-wait-") as root:
        for i, (name, old, new, mode, expected) in enumerate(CASES):
            if source.count(old) != 1:
                raise ValueError(f"变异锚点不唯一：{old}")
            code = source.replace(old, new)
            if mode == "gland0":
                call = "    for (int i = 0; i < s->ncb; i++)"
                if code.count(call) != 1:
                    raise ValueError("找不到唯一的延迟回调循环")
                code = code.replace(call, "    " + old + "\n" + call)
            src = pathlib.Path(root) / f"wait_{i}.c"
            exe = src.with_suffix("")
            src.write_text(code, encoding="utf-8")
            command = [str(src) if arg == EXEC else arg for arg in compiler]
            cc_cache.run([*command, "-o", str(exe)], check=True, timeout=120)
            args = ["--lrw-readwait"] if mode == "lrw" else ["--sync-wait", mode]
            if mode == "defer":
                args = ["--lrw-defer"]
            result = subprocess.run([str(exe), *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, timeout=15)
            failures = [s for s in result.stdout.splitlines() if s.startswith("【红】") and expected in s]
            if result.returncode != 1 or not failures:
                raise RuntimeError(f"{name} 未命中预期断言，退出码 {result.returncode}\n{result.stdout}")
            print(f"【负对照开始】{name}\n{failures[0]}\n【负对照结束】", flush=True)
    print(f"SyncWait {len(CASES)} 个变异全部命中指定断言")


if __name__ == "__main__":
    if len(sys.argv) < 3 or sys.argv[1] != "--":
        sys.exit("用法：sync_wait_mutation_test.py -- <宿主回放单测编译命令>")
    main(sys.argv[2:])
