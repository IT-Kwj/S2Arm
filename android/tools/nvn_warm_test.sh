#!/usr/bin/env bash
# 首次使用准备下沉：预热调度（nvn_warm.c）的时序合同（宿主，确定性，无 GPU）。
#   ① 先程序、后管线：程序清单（含在途重试）走完才取管线；
#   ② 在途重试：build 返回 1 的条目会被重试并最终发布，不丢；
#   ③ 计数：失败条目计入 failed、不阻塞其它条目；
#   ④ Stop（快落盘）：返回 0、线程退出、两个 owner 的清单都落盘、后台静默被调用；
#   ⑤ Stop（慢落盘 3 秒）：返回 1、记「未完成」、耗时远小于这次落盘——落盘归预热线程，交互线程绝不做文件 IO；
#      到点后后台继续写完（旧文件在此之前保留）；
#   ⑥ 没有预热线程（开关关 / 线程起不来）：落盘归一次性 saver，Stop 同样有界；
#   ⑦ 负对照：把持久化挪回 Stop 调用线程 → ⑤ 必须变红（复现复核的 900.1 毫秒）；
#   ⑧ 宿主读的进度 s2a_warm_progress：phase / total / done / rate / pending_first 按闸逐段核对；
#   ⑨ 读进度与预热并发，TSan 0 告警；负对照：done 漏数失败的程序行 → ⑧ 必须变红。
# 蓝本：graphics/nvn/gfx/nvn/nvn_mtl.m warm_start / pso_pend（后台清单预热、首帧不等）；合同见 nvn_warm.h。
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
android="$repo/android"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
CFLAGS=(-std=gnu11 -O1 -Wall -Wextra -Werror -pthread -D_GNU_SOURCE
  -I "$android/native" -I "$android/native/nvn"
  -I "$repo/graphics/nvn/replay" -I "$repo/graphics/nvn/gfx/nvn" -I "$repo/graphics/nvn/gfx/nvn/include")
cc_bin="${CC:-cc}"
# nvn_warm.c 的 warm_pin_little 弱引用 s2a_capacity_pin_little（capacity_affinity.cpp 提供，本测不链）：ELF 认未定义弱符号，
#   苹果 ld 要逐个放行。放行集按源码弱声明推出（tools/weak_link_decl.py）；本脚本每次编译都直接链接，放进 CFLAGS 一处生效
if [ "$(uname -s)" = Darwin ]; then read -r -a weak <<< "$(python3 "$repo/tools/weak_link_decl.py" flags nvnwarm)"; CFLAGS+=("${weak[@]}"); fi
# 只替换时间源和短等待；启动、停止、落盘仍走生产调度。
sed -e '/^static int64_t warm_now_ms(void) {/a\
    extern int64_t retry_clock_ms(void); return retry_clock_ms();
' -e '/^static int warm_sleep_or_stop(uint32_t ms) {/a\
    if (ms <= WARM_TICK_MS) { extern void retry_sleep(unsigned); retry_sleep(ms); return 0; }
' "$android/native/nvn/nvn_warm.c" >"$tmp/retry.c"
"$cc_bin" "${CFLAGS[@]}" -o "$tmp/retry" "$android/tests/nvn_warm_test.c" "$tmp/retry.c"
for kind in prog pipe prog-timeout pipe-timeout; do NVK_TEST_RETRY_CLOCK=$kind "$tmp/retry"; done
sed 's/t->delay_ms \*= 2/t->delay_ms *= 1/' "$tmp/retry.c" >"$tmp/nobackoff.c"
"$cc_bin" "${CFLAGS[@]}" -o "$tmp/nobackoff" "$android/tests/nvn_warm_test.c" "$tmp/nobackoff.c"
for kind in prog pipe; do
    if NVK_TEST_RETRY_CLOCK=$kind "$tmp/nobackoff" >"$tmp/bad.log" 2>&1; then exit 1; fi
    grep 'no retry backoff' "$tmp/bad.log"
done
"$cc_bin" "${CFLAGS[@]}" -o "$tmp/t" "$android/tests/nvn_warm_test.c" "$android/native/nvn/nvn_warm.c"
NVK_TEST_STOP_ONLY=1 "$tmp/t"
NVK_TEST_PERIODIC=1 "$tmp/t"                 # 纯热度不刷定期落盘日志，停局仍保存
NVK_TEST_PERIODIC=1 NVK_TEST_PERIODIC_PUBLISH=1 NVK_TEST_LONGFRAME=1 "$tmp/t"  # 管线载荷落盘及诊断行
NVK_WARM_OFF=1 "$tmp/t"                      # ⑦ 开关关 + 无预热线程时的快落盘（saver）
NVK_WARM_SLOW_SAVE_US=3000000 "$tmp/t"        # ⑤ 慢落盘：Stop 必须有界
NVK_WARM_OFF=1 NVK_WARM_SLOW_SAVE_US=3000000 "$tmp/t"   # ⑥ 没有预热线程 + 慢落盘
NVK_TEST_PROGRESS=1 "$tmp/t"                 # ⑧ 进度读数
NVK_TEST_BURST=on "$tmp/t"                   # ⑩ 成批新配方：开局 5 秒提前落一次，不等 10 秒定期（nvn_warm_burst.h）
NVK_TEST_BURST=off "$tmp/t"                  # ⑩ 开关 nvk_warm_burst_save=0：10 秒前不提前落盘
NVK_TEST_BURST=prog "$tmp/t"                 # ⑩ 新内容在程序清单（管线 0 条）：同样提前落一次
NVK_TEST_BURST=hot "$tmp/t"                  # ⑩ 只是反复使用（热度变、载荷不变）：不提前落盘
NVK_TEST_BURST=plc "$tmp/t"                  # ⑪ 驱动管线缓存：一批新管线安静 2 秒后叫后端写出一次，不等建下一条
NVK_TEST_BURST=plcmix "$tmp/t"               # ⑪ 预热线程同时一直在建（真机冷局）：绘制路径那批照样叫 1 次
NVK_TEST_BURST=plcwarm "$tmp/t"              # ⑪ 只有预热线程建、绘制路径 0 条：不叫
NVK_TEST_BURST=plctrickle "$tmp/t"           # ⑪ 绘制路径一直零星新建、从不安静（真机首遇一批拖十几秒）：每 5 秒叫一次，9.5 秒内 2 次
NVK_TEST_BURST=plcoff "$tmp/t"               # ⑪ 开关 nvk_warm_burst_save=0：不叫
NVK_TEST_BURST=plcbusy "$tmp/t"              # ⑪ 后端正在写：不叫第二份
# ⑩ 负对照：判据恒不到（只靠周期落盘）→ on 必须红在「one early save」
"$cc_bin" "${CFLAGS[@]}" -DNVN_WARM_NEG_NO_BURST -o "$tmp/t_noburst" "$android/tests/nvn_warm_test.c" "$android/native/nvn/nvn_warm.c"
if NVK_TEST_BURST=on "$tmp/t_noburst" > "$tmp/noburst.log" 2>&1; then echo "负对照失效：去掉成批落盘后 ⑩ 仍绿" >&2; exit 1; fi
grep -q "one early save" "$tmp/noburst.log" || { cat "$tmp/noburst.log" >&2; echo "负对照红在别处" >&2; exit 1; }
echo "负对照·预期：PASS: 去掉成批落盘 → ⑩ 红在 one early save"
if NVK_TEST_BURST=plc "$tmp/t_noburst" > "$tmp/noplc.log" 2>&1; then echo "负对照失效：去掉成批判据后 ⑪ 仍绿" >&2; exit 1; fi
grep -q "one early driver cache write" "$tmp/noplc.log" || { cat "$tmp/noplc.log" >&2; echo "负对照红在别处" >&2; exit 1; }
echo "负对照·预期：PASS: 去掉成批判据 → ⑪ 红在 one early driver cache write"
# ⑪ 负对照：数经缓存建出的总数（第一版的写法，真机冷局一次没叫）→ plcmix 必须红在「one early driver cache write」
sed 's/const uint64_t draws = warm_draw_builds();   \/\/ 驱动缓存判据输入/const uint64_t draws = st.created;   \/\/ 驱动缓存判据输入/' "$android/native/nvn/nvn_warm.c" > "$tmp/nvn_warm_total.c"
cmp -s "$android/native/nvn/nvn_warm.c" "$tmp/nvn_warm_total.c" && { echo "负对照没改到源码（锚点变了）" >&2; exit 1; }
"$cc_bin" "${CFLAGS[@]}" -o "$tmp/t_total" "$android/tests/nvn_warm_test.c" "$tmp/nvn_warm_total.c"
if NVK_TEST_BURST=plcmix "$tmp/t_total" > "$tmp/total.log" 2>&1; then echo "负对照失效：数总数时 plcmix 仍绿" >&2; exit 1; fi
grep -q "one early driver cache write" "$tmp/total.log" || { cat "$tmp/total.log" >&2; echo "负对照红在别处" >&2; exit 1; }
echo "负对照·预期：PASS: 数经缓存建出总数 → ⑪ plcmix 红在 one early driver cache write"
# ⑪ 负对照：等这批安静 2 秒（第二版的写法，真机 pb_C4 批尾没写进去）→ plctrickle 必须红在「a write every 5 s」
"$cc_bin" "${CFLAGS[@]}" -DWARM_PLC_QUIET_MS=2000 -o "$tmp/t_quiet" "$android/tests/nvn_warm_test.c" "$android/native/nvn/nvn_warm.c"
if NVK_TEST_BURST=plctrickle "$tmp/t_quiet" > "$tmp/quiet.log" 2>&1; then echo "负对照失效：等安静时 plctrickle 仍绿" >&2; exit 1; fi
grep -q "a write every 5 s" "$tmp/quiet.log" || { cat "$tmp/quiet.log" >&2; echo "负对照红在别处" >&2; exit 1; }
echo "负对照·预期：PASS: 等这批安静 → ⑪ plctrickle 红在 a write every 5 s"
# ⑪ 负对照：去掉清单的「绘制路径新建后落盘」（只剩按清单新内容、等安静的那条）→ plc 必须红在「one early manifest save」
sed 's/} else if (sv->burst_on \&\& warm_burst_due(\&sv->draw,/} else if (0 \&\& warm_burst_due(\&sv->draw,/' "$android/native/nvn/nvn_warm.c" > "$tmp/nvn_warm_nodraw.c"
cmp -s "$android/native/nvn/nvn_warm.c" "$tmp/nvn_warm_nodraw.c" && { echo "负对照没改到源码（锚点变了）" >&2; exit 1; }
"$cc_bin" "${CFLAGS[@]}" -o "$tmp/t_nodraw" "$android/tests/nvn_warm_test.c" "$tmp/nvn_warm_nodraw.c"
if NVK_TEST_BURST=plc "$tmp/t_nodraw" > "$tmp/nodraw.log" 2>&1; then echo "负对照失效：没有绘制路径落盘时 plc 仍绿" >&2; exit 1; fi
grep -q "one early manifest save" "$tmp/nodraw.log" || { cat "$tmp/nodraw.log" >&2; echo "负对照红在别处" >&2; exit 1; }
echo "负对照·预期：PASS: 去掉绘制路径新建后落盘 → ⑪ plc 红在 one early manifest save"
# ⑩ 负对照：只数管线新配方（不数程序清单载荷变更）→ prog 必须红在「one early save」
sed 's/const uint64_t news = ps.changed + qs.recorded;/const uint64_t news = qs.recorded;/' "$android/native/nvn/nvn_warm.c" > "$tmp/nvn_warm_pipeonly.c"
cmp -s "$android/native/nvn/nvn_warm.c" "$tmp/nvn_warm_pipeonly.c" && { echo "负对照没改到源码（锚点变了）" >&2; exit 1; }
"$cc_bin" "${CFLAGS[@]}" -o "$tmp/t_pipeonly" "$android/tests/nvn_warm_test.c" "$tmp/nvn_warm_pipeonly.c"
if NVK_TEST_BURST=prog "$tmp/t_pipeonly" > "$tmp/pipeonly.log" 2>&1; then echo "负对照失效：只数管线时 prog 仍绿" >&2; exit 1; fi
grep -q "one early save" "$tmp/pipeonly.log" || { cat "$tmp/pipeonly.log" >&2; echo "负对照红在别处" >&2; exit 1; }
echo "负对照·预期：PASS: 只数管线新配方 → ⑩ prog 红在 one early save"
# 纯判据（手算期望：安静 2 秒 / 间隔 5 秒 / 至少 16 条）与它的负对照
"$cc_bin" -std=gnu11 -Wall -Wextra -Werror -I "$android/native/nvn" -o "$tmp/burst" "$android/tests/nvn_warm_burst_test.c"
"$tmp/burst"
"$cc_bin" -std=gnu11 -Wall -Wextra -Werror -DNVN_WARM_NEG_NO_BURST -I "$android/native/nvn" -o "$tmp/burst_neg" "$android/tests/nvn_warm_burst_test.c"
if "$tmp/burst_neg" > "$tmp/burst_neg.log"; then echo "负对照失效：判据恒不到时纯判据单测仍绿" >&2; exit 1; fi
echo "负对照·预期：PASS: 纯判据 $(tail -1 "$tmp/burst_neg.log")"
"$cc_bin" -std=gnu11 -Wall -Wextra -Werror -DNVN_WARM_NEG_NO_YIELD -I "$android/native/nvn" -o "$tmp/yield_neg" "$android/tests/nvn_warm_burst_test.c"
if "$tmp/yield_neg" > "$tmp/yield_neg.log"; then echo "负对照失效：规范预热不让路时纯判据单测仍绿" >&2; exit 1; fi
grep -q "FAIL: 绘制路径正有 1 条在建：让路" "$tmp/yield_neg.log" || { cat "$tmp/yield_neg.log" >&2; echo "负对照红在别处" >&2; exit 1; }
echo "负对照·预期：PASS: 不让路 → 「绘制路径正有 1 条在建：让路」红"
NVK_TEST_LIBPACK_GFX=pass "$tmp/t"
NVK_TEST_LIBPACK_GFX=stop "$tmp/t"
NVK_TEST_LIBPACK_GFX=nopool "$tmp/t"          # 配方没交进并行预热池：不建、不收尾，计划照常释放
NVK_TEST_ALIAS_FIRST=bg "$tmp/t"              # Step 2D10-A：变体程序先于管线（0 丢单、0 5 秒空等）
NVK_TEST_ALIAS_FIRST=legacy "$tmp/t"          # Step 2D10-A：nvk_warm_alias_first=0 回退验证失败与溢出如实上报
NVK_TEST_GPL_WARM=1 "$tmp/t"                  # GPL 并行预热：非阻塞启动 + seal 时序 + stop 回收
"$cc_bin" "${CFLAGS[@]}" -g -fsanitize=address -o "$tmp/asan" "$android/tests/nvn_warm_test.c" "$android/native/nvn/nvn_warm.c"
ASAN_OPTIONS=halt_on_error=1 NVK_TEST_ALIAS_FIRST=bg "$tmp/asan"
"$cc_bin" "${CFLAGS[@]}" -g -fsanitize=thread -o "$tmp/tsan" "$android/tests/nvn_warm_test.c" "$android/native/nvn/nvn_warm.c"
# Linux 上关地址随机化再跑：mmap_rnd_bits 调高的内核（WSL2 为 32）上 TSan 的影子内存映射会撞上，程序起不来；只改本进程，不动系统设置
tsan_run=(); [ "$(uname -s)" = Linux ] && tsan_run=(setarch "$(uname -m)" -R)
TSAN_OPTIONS="halt_on_error=1 exitcode=66" NVK_TEST_PROGRESS_RACE=1 ${tsan_run[@]+"${tsan_run[@]}"} "$tmp/tsan"   # ⑨ 读进度与预热并发：有告警就以 66 退出
TSAN_OPTIONS="halt_on_error=1 exitcode=66" NVK_TEST_ALIAS_FIRST=bg ${tsan_run[@]+"${tsan_run[@]}"} "$tmp/tsan"
TSAN_OPTIONS="halt_on_error=1 exitcode=66" NVK_TEST_GPL_WARM=1 ${tsan_run[@]+"${tsan_run[@]}"} "$tmp/tsan"

# ---- 负对照：done 漏数失败的程序行（⑧ 第二批含固定失败的 3 号，done 停在 5 等不到 6，必须变红）----
python3 - "$android/native/nvn/nvn_warm.c" "$tmp/nvn_warm_done_neg.c" <<'PY'
import sys, pathlib
src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
s = src.read_text()
needle = "atomic_load(&g_prog_built) + atomic_load(&g_prog_failed) + "
assert s.count(needle) == 1, "负对照锚点失效：warm_rows_done 的求和式不唯一（改结构后要同步这里）"
dst.write_text(s.replace(needle, "atomic_load(&g_prog_built) + ", 1))
PY
"$cc_bin" "${CFLAGS[@]}" -o "$tmp/neg_done" "$android/tests/nvn_warm_test.c" "$tmp/nvn_warm_done_neg.c"
ulimit -c 0 || true
echo '【负对照开始】done 漏数失败的程序行'   # 反证按设计红的输出不进门禁红步摘要；真失败的【红】打在段外
set +e
( NVK_TEST_PROGRESS=1 "$tmp/neg_done" > "$tmp/neg_done.out" 2>&1 ) 2>/dev/null
neg_done_rc=$?
set -e
if [ "$neg_done_rc" -eq 0 ]; then
  echo '【负对照结束】'
  cat "$tmp/neg_done.out"
  echo "【红】负对照没有变红：done 漏数失败行后进度用例仍然通过（用例没有守住 done 的计数）"
  exit 1
fi
echo "负对照·预期：负对照红（预期），进度用例的断言落在了 done 计数上："
grep -E '再发 4 张|Assertion' "$tmp/neg_done.out" | head -3 || true
echo '【负对照结束】'

# ---- 负对照：持久化挪回 Stop 调用线程（复核报的形态）----
# 在 nvk_warm_stop 入口直接落盘并置完成标志：落盘就成了交互线程上的同步文件 IO，⑤ 必须变红。
python3 - "$android/native/nvn/nvn_warm.c" "$tmp/nvn_warm_neg.c" <<'PY'
import sys, pathlib
src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
s = src.read_text()
# 锚点一：在 Stop 入口做同步落盘（复核报的形态）。
needle_stop = "int nvk_warm_stop(void) {\n"
assert s.count(needle_stop) == 1, "负对照锚点失效：nvk_warm_stop 的定义行不唯一（改结构后要同步这里）"
s = s.replace(needle_stop, needle_stop + '    { warm_persist(1, "负对照"); atomic_store(&g_saved, 1); }   /* 负对照：持久化挪回 Stop 线程 */\n', 1)
# 锚点二：预热线程退出路径不再落盘（否则它还会在后台再写一遍，把耗时叠成两倍，读数对不上复核的 900 毫秒）。
needle_exit = "    warm_progress(\"收工（Stop）\");\n    warm_persist_stop();\n"
assert s.count(needle_exit) == 1, "负对照锚点失效：warm_exit_stop 里的落盘调用不唯一（改结构后要同步这里）"
s = s.replace(needle_exit, "    warm_progress(\"收工（Stop）\");\n    atomic_store(&g_saved, 1);   /* 负对照：退出路径不落盘 */\n", 1)
dst.write_text(s)
PY
"$cc_bin" "${CFLAGS[@]}" -o "$tmp/neg" "$android/tests/nvn_warm_test.c" "$tmp/nvn_warm_neg.c"
ulimit -c 0 || true   # 负对照会 abort（断言失败），不要在门禁机上留 core
echo '【负对照开始】持久化挪回 Stop 调用线程'
set +e
( NVK_WARM_SLOW_SAVE_US=3000000 "$tmp/neg" > "$tmp/neg.out" 2>&1 ) 2>/dev/null   # 外层 2>/dev/null：吞掉 shell 的 "Aborted" 行
neg_rc=$?
set -e
if [ "$neg_rc" -eq 0 ]; then
  echo '【负对照结束】'
  cat "$tmp/neg.out"
  echo "【红】负对照没有变红：把持久化挪回 Stop 线程后，慢落盘用例仍然通过（用例没有守住 Stop 预算）"
  exit 1
fi
echo "负对照·预期：负对照红（预期），慢落盘用例的断言落在了 Stop 预算上："
grep -E 'Stop 耗时|Assertion' "$tmp/neg.out" | head -3 || true
echo '【负对照结束】'

# ---- 负对照：Step 2D10-A 撤掉变体先行调序 / 撤掉调度失败如实上报 ----
echo '【负对照开始】变体先行、失败如实上报、整包配方排在上一局清单之后'
python3 - "$android/native/nvn/nvn_warm.c" "$tmp" <<'PY'
import pathlib, sys
src, out = map(pathlib.Path, sys.argv[1:])
s = src.read_text()
edits = {
    'alias-after-pipe': (
        'g_alias_first = nvn_plat_flag("nvk_warm_alias_first", 1) != 0;',
        'g_alias_first = nvn_plat_flag("nvk_warm_alias_first", 0) != 0;',
    ),
    'hide-sched-pipe-failed': (
        'const uint64_t pipe_failed = pipe_sched_failed > qs.failed ? pipe_sched_failed : qs.failed;',
        'const uint64_t pipe_failed = qs.failed; (void)pipe_sched_failed;',
    ),
}
# 配方交池后不登记要停池：停局时计划在池还在建时就释放（替身 nvk_gfx_warm_end 断言池已停）
edits['pool-not-stopped'] = (
    'gpl_warm_active = 1;   // 停局时 nvk_gpl_warm_stop 先收齐各路，计划才释放',
    '(void)0;',
)
edits['recipes-first'] = (
    'int gfx_count = 0, gfx_at = -1;',
    'int gfx_count = nvk_gfx_warm_begin(&gfx, warm_gfx_stopping, NULL), gfx_at = 0;',
)
for name, (before, after) in edits.items():
    assert s.count(before) == 1, name
    (out / f'{name}.c').write_text(s.replace(before, after, 1))
PY
for mutant in alias-after-pipe hide-sched-pipe-failed recipes-first pool-not-stopped; do
    "$cc_bin" "${CFLAGS[@]}" -o "$tmp/$mutant" "$android/tests/nvn_warm_test.c" "$tmp/$mutant.c"
    case "$mutant" in
        alias-after-pipe) af_mode=bg; assert_name=g_alias_order_violation ;;
        hide-sched-pipe-failed) af_mode=legacy; assert_name='失败 4' ;;
        recipes-first) af_mode=; assert_name='recipes run after last session' ;;
        pool-not-stopped) af_mode=; assert_name='g_pool_live' ;;
    esac
    mode=(NVK_TEST_ALIAS_FIRST="$af_mode"); [ -n "$af_mode" ] || mode=(NVK_TEST_LIBPACK_GFX=run)
    [ "$mutant" = pool-not-stopped ] && mode=(NVK_TEST_LIBPACK_GFX=stop)
    if env "${mode[@]}" "$tmp/$mutant" >"$tmp/$mutant.out" 2>&1; then
        echo '【负对照结束】'; cat "$tmp/$mutant.out"; echo "【红】负对照没有变红：$mutant 后用例仍然通过"; exit 1
    fi
    grep -E "[Aa]ssertion.*$assert_name" "$tmp/$mutant.out" || { echo '【负对照结束】'; cat "$tmp/$mutant.out"; echo "【红】负对照红错了地方：$mutant 没命中 $assert_name 断言"; exit 1; }
    echo "负对照·预期：PASS: $mutant 命中 $assert_name 断言"
done
echo '【负对照结束】'
