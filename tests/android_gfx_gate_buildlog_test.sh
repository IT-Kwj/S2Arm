#!/bin/bash
# 门禁覆盖：android/native/gfx_plat/gate.sh
# 安卓新图形层门禁钩子构建失败时要看得到原因（12-02 门禁 004ba77dd0924086：platform.c 编译失败，钩子只打过滤后的
#   error / undefined symbol / FAILED 行，编译器被信号杀掉时日志里没有这几个词，「未定义符号见上」上面什么都没有）。
# 做法：骨架仓库里放真钩子与 cmake_pick.sh，假 cmake 配置成功、构建只吐一句不含这几个词的原因后退 1。
# 期望值手算：钩子退非 0；输出里有那句原因（日志末尾原样打出）、有「构建退出码 1」。
# 负对照：同一骨架换回修前那一行（只打过滤结果）→ 那句原因看不到。
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(cd "$(mktemp -d)" && pwd -P); bad=0
trap 'rm -rf "$T"' EXIT
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
REASON='s2a-test: clang was killed by signal 9 while compiling platform.c'
mkdir -p "$T/bin" "$T/ndk/build/cmake" && : > "$T/ndk/build/cmake/android.toolchain.cmake"
cat > "$T/bin/cmake" <<EOF
#!/bin/bash
case " \$* " in
  *" --build "*) echo '[1/2] Building C object native/runtime/tracking/platform.c.o'; echo 'FAILED: native/runtime/tracking/platform.c.o'
                 echo 'clang --target=aarch64-linux-android34 -c platform.c'; echo '$REASON'; exit 1 ;;
  *) exit 0 ;;
esac
EOF
printf '#!/bin/bash\nexit 0\n' > "$T/bin/ctest"; printf '#!/bin/bash\nexit 0\n' > "$T/bin/ninja"; chmod +x "$T/bin/"*
run() {   # $1 骨架目录：里面的 gate.sh 用 dirname/../../.. 找仓库根
    mkdir -p "$1/android/native/gfx_plat" "$1/android/tools"
    cp "$H/android/tools/cmake_pick.sh" "$1/android/tools/"
    ( cd "$1" && CMAKE="$T/bin/cmake" PATH="$T/bin:$PATH" ANDROID_HOME= ANDROID_SDK_ROOT= HOME="$T" ANDROID_NDK_HOME="$T/ndk" \
        bash android/native/gfx_plat/gate.sh 2>&1 )
}
cp "$H/android/native/gfx_plat/gate.sh" "$T/a.sh"; mkdir -p "$T/r1/android/native/gfx_plat"; cp "$T/a.sh" "$T/r1/android/native/gfx_plat/gate.sh"
out=$(run "$T/r1"); rc=$?
ck "构建失败时钩子退非 0（真结果 rc=${rc}）" '[ "$rc" -ne 0 ]'
ck "日志末尾原样打出、看得到不含关键词的失败原因" 'grep -qF "$REASON" <<< "$out"'
ck "红行带构建退出码 1" 'grep -qF "构建退出码 1" <<< "$out"'
echo "【负对照开始】修前那一行：只打过滤后的 error / undefined symbol / FAILED"
mkdir -p "$T/r0/android/native/gfx_plat"
python3 - "$T/a.sh" "$T/r0/android/native/gfx_plat/gate.sh" <<'PY'
import sys
s = open(sys.argv[1], encoding='utf-8').read()
i = s.index('rc=0; "$cm" --build'); j = s.index('\nfi\n', i) + 4
old = ('"$cm" --build "$out" --target s2arm_android > "$out/build.log" 2>&1 \\\n'
       "  || { grep -E 'error|undefined symbol|FAILED' \"$out/build.log\" | head -20; echo \"【红】安卓门禁：新层取值编译或链接失败（未定义符号见上）\"; exit 1; }\n")
open(sys.argv[2], 'w', encoding='utf-8').write(s[:i] + old + s[j:])
PY
nrc=$?   # 造不出修前版本（钩子里的标记改了 → .index 抛错）时下面两项对着不存在的脚本也会绿：负对照空转，当场判红（12-21）
ck "负对照：造得出修前版本（标记 rc=0; \"\$cm\" --build 在钩子里，真结果 rc=${nrc}）" '[ "$nrc" = 0 ] && [ -s "$T/r0/android/native/gfx_plat/gate.sh" ]'
out0=$(run "$T/r0"); rc0=$?
ck "负对照：修前也退非 0（真结果 rc=${rc0}）" '[ "$rc0" -ne 0 ]'
ck "负对照：修前看不到失败原因" '! grep -qF "$REASON" <<< "$out0"'
echo "【负对照结束】"
[ "$bad" = 0 ] && echo "安卓图形层门禁钩子构建失败打日志：期望 原因可见 / 修前不可见 → 真结果 全通" || { echo "【红】安卓图形层门禁钩子构建失败打日志：有不通项（见上）"; exit 1; }
