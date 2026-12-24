#!/usr/bin/env bash
# 新回放层首用管线异步的绘制级宿主用例（android/tests/nvk_pipe_async_draw_test.c）：
# 真 rp_draw.c / rp_pass.c + 真 nvn_vk_pipe_demand.c / nvn_pipe_pend.c / nvn_first_use.c，后端用 t_nvn_replay.c 的替身、建管线换成可控闸。
# 两组开关值各跑一个进程（main：item 30 / frame 100 / unsafe 300 ms；unbounded：unsafe 0 = 不设限），再在 ASan 下各跑一遍。
# 负对照（S2A_PA_NEG=skip_safe|budget|epoch|peek_state|peek_write|peek_plan|peek_queue|peek_dss|peek_fetch|peek_build|peek_busy|peek_resume|peek_compute|peek_cclaim|peek_cdirty|peek_cshort|peek_cfailed|peek_cticket|peek_tensor）：把对应一处改成典型错误写法后编，期望红。无 GPU。
#   peek_*：首遇推演（rp_peek.inc）——不处理状态命令 / 延后句柄写回录制 / 通道只按本笔的槽 / 不看队列里排着的提交 / 只改深度模板不求新配方 / 程序不在手不取库
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
cc="${CC:-cc}"
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
rp=graphics/nvn/replay
draw="$repo/$rp/rp_draw.c"; demand="$repo/android/native/nvn/nvn_vk_pipe_demand.c"
state_c="$repo/$rp/rp_state.c"; pass_c="$repo/$rp/rp_pass.c"
mut() {   # mut 源 目标 锚点 换成：锚点必须正好一处
    python3 - "$1" "$2" "$3" "$4" <<'PY'
import sys; src, dst, a, b = sys.argv[1:]; s = open(src).read()
if s.count(a) != 1: raise SystemExit('负对照锚点变了：' + a)
open(dst, 'w').write(s.replace(a, b))
PY
}
case "${S2A_PA_NEG:-}" in
    '') ;;
    skip_safe) python3 - "$draw" "$tmp/rp_draw.c" 'const int why_not = rp_fu_skip_why(rt, pd, rp_fu_storage_write());' 'const int why_not = (rp_fu_skip_why(rt, pd, rp_fu_storage_write()), 0);' <<'PY'   # 不可跳理由一律判成 0（可跳）：首帧 / SSBO / 遮挡的「按理由等」断言红
import sys; src, dst, a, b = sys.argv[1:]; s = open(src).read()
if s.count(a) != 1: raise SystemExit('负对照锚点变了：' + a)
open(dst, 'w').write(s.replace(a, b))
PY
        draw="$tmp/rp_draw.c" ;;
    budget) python3 - "$draw" "$tmp/rp_draw.c" 'if (may_skip) s2a_fu_budget_spend(&g_fu_budget, frame, waited);' '(void)waited;' <<'PY'
import sys; src, dst, a, b = sys.argv[1:]; s = open(src).read()
if s.count(a) < 1: raise SystemExit('负对照锚点变了：' + a)
open(dst, 'w').write(s.replace(a, b))
PY
        draw="$tmp/rp_draw.c" ;;
    epoch) python3 - "$demand" "$tmp/nvn_vk_pipe_demand.c" 'static int dem_gen_live(uint64_t gen) { return atomic_load_explicit(&g_gen, memory_order_acquire) == gen; }' 'static int dem_gen_live(uint64_t gen) { (void)gen; return 1; }' <<'PY'
import sys; src, dst, a, b = sys.argv[1:]; s = open(src).read()
if s.count(a) != 1: raise SystemExit('负对照锚点变了：' + a)
open(dst, 'w').write(s.replace(a, b))
PY
        demand="$tmp/nvn_vk_pipe_demand.c" ;;
    peek_state|peek_queue|peek_dss|peek_fetch|peek_build|peek_busy|peek_resume|peek_compute|peek_cclaim|peek_cdirty|peek_cshort|peek_cfailed|peek_cticket|peek_tensor)   # rp_peek.inc 由 rp_draw.c 收进来：拷一份 rp_draw.c 到同目录，引号 include 先找它旁边的
        cp "$draw" "$tmp/rp_draw.c"; draw="$tmp/rp_draw.c"
        case "$S2A_PA_NEG" in
            peek_state) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" '            default: (void)rp_state_apply(' '            case OP_BIND_STATE: break;
            default: (void)rp_state_apply(' ;;
            peek_queue) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" 'k->nq = nvn_aq_peek ? nvn_aq_peek(k->queued, PK_QUEUED_MAX) : 0;' 'k->nq = 0;' ;;
            peek_dss) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" 'const int pipe = (k->dirty & (RP_CHG_PIPE | RP_CHG_DSS)) ||' 'const int pipe = (k->dirty & RP_CHG_PIPE) ||' ;;
            peek_fetch) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" 'const int want_fetch = pk_rc == 1;' 'const int want_fetch = 0 && pk_rc == 1;' ;;
            peek_build) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" 'if (build_here && nvn_vk_pipe_demand_claim &&' 'if (0 && build_here && nvn_vk_pipe_demand_claim &&' ;;   # 取到后只踢不建（修前）
            peek_busy) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" '(!rp_shader_peek_fetch_busy || !rp_shader_peek_fetch_busy())' '1' ;;   # 忽略积压
            peek_resume) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" 'if (g_pk.resumable == 1 || (g_pk.resumable == 2 && g_pk.sub_seq == g_pk_subseq)) {' 'if (0) {' ;;   # 接手时不接着推（修前）
            peek_cticket) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" 'static void rp_peek_reset(void) {' 'static void rp_peek_reset(void) { g_pk_cs_seq = 0;' ;;
            peek_cshort) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" 'memcmp(bucket[i].identity, identity, 32)' 'memcmp(bucket[i].identity, identity, 8)' ;;
            peek_cfailed) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" 'ok ? expected | 1 : 0' 'ok ? expected | 1 : expected' ;;
            peek_cdirty) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" 'if (nvn_gpu_ok(cr) && cp && nvn_gpu_cpipe_prepare_dirty) nvn_gpu_cpipe_prepare_dirty(cp);' 'if (0) nvn_gpu_cpipe_prepare_dirty(cp);' ;;   # 后台不备脏页变体（修前）
            peek_tensor) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" '    if (tensor_net(k->S.skey[5])) return;' '    if (0 && tensor_net(k->S.skey[5])) return;' ;;   # 推演照推张量网络层（#3130 修前）
            peek_compute) mut "$repo/$rp/rp_peek.inc" "$tmp/rp_peek.inc" 'case OP_DISPATCH: pk_dispatch(k);' 'case OP_DISPATCH: if (0) pk_dispatch(k);' ;;   # 推演不看派发（修前）
            peek_cclaim) mut "$draw" "$tmp/rp_draw.c.x" '        rp_peek_on_claim();   // 首遇推演：计算管线首遇' '        if (0) rp_peek_on_claim();   // 首遇推演：计算管线首遇'; mv "$tmp/rp_draw.c.x" "$tmp/rp_draw.c" ;;   # 计算管线首遇不触发推演（修前）
        esac ;;
    peek_write) mut "$state_c" "$tmp/rp_state.c" 'uint64_t *h = live ? (uint64_t *)b->h : tmp.h;' 'uint64_t *h = (uint64_t *)b->h;'; state_c="$tmp/rp_state.c" ;;
    peek_plan) mut "$pass_c" "$tmp/rp_pass.c" 'else set = (uint8_t)(select_colors_rt(rt, plan_writes(rec, chmask, w0, all)) & all);' 'else { (void)rec; (void)chmask; set = w0; }'; pass_c="$tmp/rp_pass.c" ;;
    *) echo "未知负对照 $S2A_PA_NEG" >&2; exit 2 ;;
esac
incs=(-I "$repo" -I "$repo/graphics/nvn/gfx/nvn" -I "$repo/graphics/nvn/gfx/nvn/include" -I "$repo/graphics/nvn/gfx/tex" -I "$repo/$rp" -I "$repo/android/native/nvn")
srcs=("$repo/android/tests/nvk_pipe_async_draw_test.c" "$repo/graphics/nvn/tests/nvn_clear_view_unused.c")
for f in rp_exec.c rp_split.c rp_copy_t2b.c rp_clear_tex.c rp_draw_tex.c rp_entry.c rp_res.c rp_buf.c rp_present.c nvn_unimpl.c; do srcs+=("$repo/$rp/$f"); done
srcs+=("$state_c" "$pass_c")
srcs+=("$draw" "$repo/graphics/nvn/gfx/nvn/nvn_tex.c" "$repo/graphics/nvn/gfx/tex/nvn_deswizzle.c" "$demand" "$repo/android/native/nvn/nvn_pipe_pend.c" "$repo/graphics/nvn/gfx/nvn/nvn_first_use.c")
weak=(); [ "$(uname -s)" = Darwin ] && read -r -a weak <<< "$(cd "$repo" && python3 tools/weak_link_decl.py flags replay)"
flags=(-std=c11 -D_DEFAULT_SOURCE -DS2A_TEST_TS_ALLOC -DS2A_NVN_PIPE_DEMAND_TEST=1 -O1 -g -pthread -Wall -Wextra -Werror)
if [ "${1:-}" = --tsan ]; then
    "$cc" "${flags[@]}" -fsanitize=thread -fno-omit-frame-pointer "${incs[@]}" -o "$tmp/tt" "${srcs[@]}" ${weak[@]+"${weak[@]}"} -lm
    # Linux 上关掉这一个进程的地址随机化再跑：mmap_rnd_bits 调高的内核（WSL2 / Ubuntu 24.04 为 32）上 gcc 的 TSan 影子内存映射会撞上，
    # 起进程就 FATAL「unexpected memory mapping」，而且时好时坏（探针过了不代表正式跑过）；只改本进程，不动系统设置
    norand=(); [ "$(uname -s)" = Linux ] && command -v setarch > /dev/null && norand=(setarch "$(uname -m)" -R)
    for mode in main unbounded reflect-default; do
        (cd "$repo" && timeout 120 ${norand[@]+"${norand[@]}"} "$tmp/tt" "$mode")
    done
    exit 0
fi
"$cc" "${flags[@]}" "${incs[@]}" -o "$tmp/t" "${srcs[@]}" ${weak[@]+"${weak[@]}"} -lm
rc=0
(cd "$repo" && timeout 60 "$tmp/t" main) || rc=1
(cd "$repo" && timeout 60 "$tmp/t" unbounded) || rc=1
if [ -z "${S2A_PA_NEG:-}" ]; then
    (cd "$repo" && timeout 60 "$tmp/t" reflect-default) || rc=1
    "$cc" "${flags[@]}" -fsanitize=address -fno-omit-frame-pointer "${incs[@]}" -o "$tmp/ta" "${srcs[@]}" ${weak[@]+"${weak[@]}"} -lm
    leak=1; [ "$(uname -s)" = Darwin ] && leak=0
    (cd "$repo" && ASAN_OPTIONS=detect_leaks=$leak timeout 120 "$tmp/ta" main) || rc=1
    (cd "$repo" && ASAN_OPTIONS=detect_leaks=$leak timeout 120 "$tmp/ta" unbounded) || rc=1
    (cd "$repo" && ASAN_OPTIONS=detect_leaks=$leak timeout 120 "$tmp/ta" reflect-default) || rc=1
fi
[ "$rc" = 0 ] && echo "nvk_pipe_async_draw: GREEN${S2A_PA_NEG:+（负对照 ${S2A_PA_NEG}）}" || echo "nvk_pipe_async_draw: RED${S2A_PA_NEG:+（负对照 ${S2A_PA_NEG}）}"
exit $rc
