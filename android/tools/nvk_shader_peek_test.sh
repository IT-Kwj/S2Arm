#!/usr/bin/env bash
# 首遇推演不读写回放的摘要备忘（android/tests/nvk_shader_peek_test.c）：链生产 nvk_shader.c，回放核心与平台用测试里的替身。
# 负对照（每次都跑，输出包在标记里）：把推演走自己备忘的那一行去掉（推演改走回放的分离槽 / 组合槽备忘），各自必须红。
# 同 nvk_shader_lease_test.sh：要 NDK 29 的 Vulkan 头。
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
. "$repo/android/tools/ndk_toolchain.sh"
ndk=$(s2a_ndk_resolve) || { echo "NDK 29 missing (set ANDROID_NDK_HOME)" >&2; exit 2; }
tag=$(s2a_ndk_prebuilt_tag "$ndk") || exit 2
sysinc="$ndk/toolchains/llvm/prebuilt/$tag/sysroot/usr/include"
[ -f "$sysinc/vulkan/vulkan.h" ] || { echo "NDK 29 Vulkan headers missing" >&2; exit 2; }
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
shader="$repo/android/native/gfx_plat/nvk_shader.c"
build() {   # build 源 输出
    "${PYTHON:-python3}" - "$repo" "$2" "${CC:-cc}" "$sysinc" "$1" <<'PYEOF'
import sys
from pathlib import Path
repo, exe, cc, sysinc, shader = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], Path(sys.argv[4]), Path(sys.argv[5])
sys.path.insert(0, str(repo / 'android/tests'))
import host_link
native = repo / 'android/native'; gfx = repo / 'graphics/nvn'
inc = [repo/'runtime/include', native, native/'nvn', native/'direct', native/'gfx_plat',
       gfx, gfx/'replay', gfx/'gfx/nvn', gfx/'gfx/nvn/include', repo/'android/tests/vkhost']
libs = [repo/'runtime/src/direct_host.c']   # 同 nvk_shader_lease_test.sh：显式给出纯逻辑依赖，host_link 不去拉要真 Vulkan 的件
libs += [native/'direct'/f for f in ('source_store.c','control.c','input_identity.c','texture_facts.c',
                                      'json.c','compile_request.c','compiler_bind.c')]
libs += [repo/'runtime/src/s2a_sha256.c']
base = [cc, '-std=c11', '-O1', '-g', '-pthread', '-D_GNU_SOURCE', '-fsanitize=address',
        '-Wno-unused-parameter', '-Wno-unused-function', '-ffunction-sections', '-fdata-sections']
base += ['-I' + str(p) for p in inc]
base += ['-idirafter', str(sysinc)]
src = [repo/'android/tests/nvk_shader_peek_test.c', shader, *libs]
host_link.run(base + [str(p) for p in src] + ['-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections', '-lm', '-o', str(exe)],
              check=True, timeout=300, cwd=str(repo))
PYEOF
}
build "$shader" "$tmp/t"
rc=0; ASAN_OPTIONS=detect_leaks=0 "$tmp/t" || rc=1
# 负对照：去掉推演走自己备忘的那一行（推演改走回放的分离槽 / 组合槽备忘），各自必须红
echo "【负对照开始】"
for neg in sep comb; do
    if [ "$neg" = sep ]; then a='    if (S != &rp_S) return peek_fact_sig(g_peek_sep, &S->tex[st][128], 128, S);'
    else a='    if (S != &rp_S) return peek_fact_sig(g_peek_comb, S->tex[st], 32, S);'; fi
    python3 - "$shader" "$tmp/nvk_shader.c" "$a" <<'PY'
import sys; src, dst, a = sys.argv[1:]; s = open(src).read()
if s.count(a + '\n') != 1: raise SystemExit('负对照锚点变了：' + a)
open(dst, 'w').write(s.replace(a + '\n', ''))
PY
    build "$tmp/nvk_shader.c" "$tmp/t_$neg"
    if ASAN_OPTIONS=detect_leaks=0 "$tmp/t_$neg"; then echo "负对照 $neg 没变红"; rc=1; else echo "负对照 $neg 红（期望）"; fi
done
echo "【负对照结束】"
[ "$rc" = 0 ] && echo "nvk_shader_peek: GREEN" || echo "nvk_shader_peek: RED"
exit $rc
