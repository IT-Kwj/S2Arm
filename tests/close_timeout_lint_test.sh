#!/bin/bash
# 门禁覆盖：android/tests/vk/*.c android/tests/vk/*.h android/tests/vk/*.inc tools/close_timeout_lint.py
# 夹具 close 时限守卫单测（tools/close_timeout_lint.py，约 1 秒）：bash tests/close_timeout_lint_test.sh
# 期望（按规则手写）：
#   ① 全仓 android/tests/vk 下没有写死短时限的 close
#   ② 正对照：5 秒字面值、UINT64_C(5 秒)、2 秒、别的名字共 4 行全报；S2A_TEST_FENCE_NS、0、1 小时、
#      下一行断言 NVN_GPU_E_TIMEOUT、本行注明「时限语义」共 5 行不报
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; bad=0
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
cd "$H" || exit 1
o=$(python3 tools/close_timeout_lint.py 2>&1); r=$?
ck "① 全仓 close 写死短时限 0 处（rc=${r}，命中：${o:0:300}）" '[ "$r" = 0 ] && [ -z "$o" ]'
cat > "$T/bad.c" <<'X'
    GPU(nvn_gpu_close(5000000000ull, &err));
    GPU(nvn_gpu_close(UINT64_C(5000000000), &err));
    CHECK(OK(nvn_gpu_close(2000000000, &e)), "close");
    CHECK(OK(nvn_gpu_close(TIMEOUT_NS, &err)), "close: %s", err.why);
X
cat > "$T/good.c" <<'X'
    GPU(nvn_gpu_close(S2A_TEST_FENCE_NS, &err));
    CHECK(nvn_gpu_close(0, &e).code == NVN_GPU_E_TIMEOUT, "x");
    r = nvn_gpu_close(3600000000000ull, &e);
    const nvn_gpu_rc r2 = nvn_gpu_close(20000000ull, &err);
    trace_require(r2.code == NVN_GPU_E_TIMEOUT, "close did not wait");
    nvn_gpu_rc rc6 = nvn_gpu_close(200000000ull, &e);   // 时限语义：到期放弃
X
nb=$(python3 tools/close_timeout_lint.py "$T/bad.c" 2> /dev/null | grep -c .); ng=$(python3 tools/close_timeout_lint.py "$T/good.c" 2> /dev/null | grep -c .)
ck "② 正对照：坏写法 4 行全报（报 ${nb}）、好写法 0 行报（报 ${ng}）" '[ "$nb" = 4 ] && [ "$ng" = 0 ]'
[ $bad = 0 ] && echo "close_timeout_lint 单测全过" || { echo "close_timeout_lint 单测有不通"; exit 1; }
