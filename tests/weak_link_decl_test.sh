#!/bin/bash
# 门禁只看：tools/weak_link_decl.py runtime/src/* runtime/build.mk runtime/tests/mk/* runtime/tests/t_gfxmode.c graphics/nvn/Makefile graphics/nvn/gfx/* tests/vk_indirect_count/Makefile
# 弱链接登记单测（tools/weak_link_decl.py + runtime/build.mk S2A_HOST_WEAK + graphics/nvn NVN_TEST_WEAK，约 50 秒）：bash tests/weak_link_decl_test.sh
# 期望：本仓库 runtime/src 的 weak_import 全部登记 → check 退出 0、host 放行参数与 make 收到的一致；
#   临时仓库里给 gfxmode.c 加一个新弱符号并引用：只在源码登记一处 → check 绿、原生单测 gfxmode 照常编过跑过、Python 侧放行参数含它（7 处手抄归一后无需再改别处）；
#   不登记 → check 退出 1、点名这个符号与文件行（明确报错在一处），gfxmode 单测链接失败
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); T=$(cd "$T" && pwd -P); bad=0   # 物理路径：macOS 的 /var 是 /private/var 的软链，路径写法统一编译缓存才能按基准改相对
WU=-Wl,; WU=${WU}-U   # 链接放行参数前缀拼出来写：全仓 check 不许字面出现（本单测也不例外）
trap 'rm -rf "$T"' EXIT
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
o=$(cd "$H" && python3 tools/weak_link_decl.py check 2>&1); r=$?
ck "本仓库：runtime/src 的 weak_import 全部登记（rc=${r}：$(echo "$o" | tail -1)）" '[ $r = 0 ]'
py=$(cd "$H" && python3 tools/weak_link_decl.py flags host | tr ' ' '\n' | LC_ALL=C sort)
mkv=$(cd "$H" && make -s --no-print-directory -f - BUILD=$T/b s2a_print_weak <<'EOF' 2>/dev/null | tr ' ' '\n' | LC_ALL=C sort
include runtime/build.mk
s2a_print_weak:; @echo $(call S2A_WEAK_U,host)
EOF
)
# make 侧取 $(call S2A_WEAK_U,host)，不取 S2A_HOST_WEAK：后者只在 Darwin 下定义，Linux 上为空、这条必红（11-01 #1242 贡献者自检报出）
ck "Python 侧与 make 侧 host 放行参数同一份（$(echo "$py" | grep -c .) 个）" '[ -n "$py" ] && [ "$py" = "$mkv" ]'

# 负对照：临时仓库里加一个新弱符号 s2a_zz_probe（gfxmode.c 声明并引用）
git clone -q --shared "$H" "$T/c" 2> /dev/null && git -C "$T/c" checkout -q "$(git -C "$H" rev-parse HEAD)" 2> /dev/null
for f in tools/weak_link_decl.py runtime/build.mk runtime/src/gfxmode.c runtime/src/host_main.c runtime/tests/t_gfxmode.c graphics/nvn/Makefile tests/vk_indirect_count/Makefile graphics/nvn/gfx/nvn/nvn2_codec.c graphics/nvn/gfx/nvn/nvn_frame_rec.inc; do cp "$H/$f" "$T/c/$f"; done
# 编译缓存（门禁经 tools/cc_cache.sh 开的 ccache）按 CCACHE_BASEDIR 把路径改成相对才能跨次命中：临时克隆和产物目录不在门禁树下，
#   路径每次随机、58 次编译只中 2 次（11-16 门禁提速）。克隆里编、产物也放克隆的 build/ 下，基准指到克隆
[ -n "${CCACHE_BASEDIR:-}" ] && export CCACHE_BASEDIR="$T/c"
B=$T/c/build/wl; mkdir -p "$B"
cat >> "$T/c/runtime/src/gfxmode.c" <<'EOF'
void *s2a_zz_probe(void) __attribute__((weak_import));   // 单测探针：新弱符号
int s2a_zz_probe_linked(void) { return s2a_zz_probe != 0; }
EOF
o=$(cd "$T/c" && python3 tools/weak_link_decl.py check 2>&1); r=$?
ck "不登记：check 退出 1 并点名 s2a_zz_probe 与 gfxmode.c 行（rc=${r}）" '[ $r = 1 ] && [[ "$o" == *"弱符号 s2a_zz_probe（runtime/src/gfxmode.c:"* ]]'
if [ "$(uname -s)" = Darwin ]; then
  (cd "$T/c" && make -s native-test-gfxmode BUILD=$B/b1 > "$T/u.log" 2>&1); r=$?
  ck "不登记：gfxmode 单测链接失败（rc=${r}，$(grep -m1 -o '_s2a_zz_probe' "$T/u.log" || echo 未见符号名)）" '[ $r != 0 ] && grep -q _s2a_zz_probe "$T/u.log"'
fi
sed -i.bak '1a\
// 弱链接[host]：s2a_zz_probe（单测探针）' "$T/c/runtime/src/gfxmode.c"; rm -f "$T/c/runtime/src/gfxmode.c.bak"
o=$(cd "$T/c" && python3 tools/weak_link_decl.py check 2>&1); r=$?
ck "只登记一处：check 绿（rc=${r}）" '[ $r = 0 ]'
ck "只登记一处：Python 侧放行参数含它" '(cd "$T/c" && python3 tools/weak_link_decl.py flags host) | grep -q -- "${WU},_s2a_zz_probe"'
if [ "$(uname -s)" = Darwin ]; then
  (cd "$T/c" && make -s native-test-gfxmode BUILD=$B/b2 > "$T/r.log" 2>&1); r=$?
  ck "只登记一处：gfxmode 单测照常编过跑过（rc=${r}）" '[ $r = 0 ]'
fi

# graphics/nvn（11-01 t_nvn_m3 手抄放行参数漏帧录放三个符号）：直连层新引用宿主符号只登记一处，t_nvn_m3 就链得过；手写放行参数被 check 拦
sed -i.bak "s/-lc++ \$(NVN_TEST_WEAK)\$/-lc++ ${WU},_s2a_vk_xlate/" "$T/c/tests/vk_indirect_count/Makefile"; rm -f "$T/c/tests/vk_indirect_count/Makefile.bak"
o=$(cd "$T/c" && python3 tools/weak_link_decl.py check 2>&1); r=$?
ck "手写放行参数：check 退出 1 并点名文件行（rc=${r}）" '[ $r = 1 ] && [[ "$o" == *"tests/vk_indirect_count/Makefile:"*"手写了链接放行参数"* ]]'
cp "$H/tests/vk_indirect_count/Makefile" "$T/c/tests/vk_indirect_count/Makefile"
printf '\nint s2a_zz_nvnprobe(void);   /* 单测探针：直连层新引用的宿主符号 */\nint s2a_zz_nvnprobe_used(void) { return s2a_zz_nvnprobe(); }\n' >> "$T/c/graphics/nvn/gfx/nvn/hle_nvn.c"
if [ "$(uname -s)" = Darwin ]; then
  (cd "$T/c" && make -s -C graphics/nvn OUT="$B/nvn" "$B/nvn/tests/t_nvn_m3" > "$T/nu.log" 2>&1); r=$?
  ck "graphics/nvn 不登记：t_nvn_m3 链接失败（rc=${r}，$(grep -m1 -o '_s2a_zz_nvnprobe' "$T/nu.log" || echo 未见符号名)）" '[ $r != 0 ] && grep -q _s2a_zz_nvnprobe "$T/nu.log"'
fi
sed -i.bak '1a\
// 弱链接[nvntest]：s2a_zz_nvnprobe（单测探针）' "$T/c/graphics/nvn/gfx/nvn/hle_nvn.c"; rm -f "$T/c/graphics/nvn/gfx/nvn/hle_nvn.c.bak"
ck "graphics/nvn 只登记一处：nvntest 放行参数含它" '(cd "$T/c" && python3 tools/weak_link_decl.py flags nvntest) | grep -q -- "${WU},_s2a_zz_nvnprobe"'
if [ "$(uname -s)" = Darwin ]; then
  (cd "$T/c" && make -s -C graphics/nvn OUT="$B/nvn" "$B/nvn/tests/t_nvn_m3" > "$T/nr.log" 2>&1); r=$?
  ck "graphics/nvn 只登记一处：t_nvn_m3 链得过（rc=${r}）" '[ $r = 0 ]'
fi
# 场合按整词认（11-05 维护者：make 侧原先按子串收「[^]]*host[^]]*」、Python 侧按逗号拆开整词比；安卓登记 android_draw_host
#   被 make 误收进 host，c4d0a36e4 合入后 main 红）：登记一个名字含 host、但不是 host 的场合 → 两侧 host 放行参数都不含它；
#   负对照：旧的 make sed 规则会把它收进 host
sed -i.bak '1a\
// 弱链接[myhost_probe]：s2a_zz_hostlike（单测探针：场合名含 host 但不是 host）' "$T/c/runtime/src/gfxmode.c"; rm -f "$T/c/runtime/src/gfxmode.c.bak"
mk() { (cd "$T/c" && make -s --no-print-directory -f - BUILD=$T/b s2a_print_weak <<EOF 2>/dev/null
include runtime/build.mk
s2a_print_weak:; @echo \$(call S2A_WEAK_U,$1)
EOF
); }
ck "场合整词：Python 侧 host 不含 s2a_zz_hostlike" '! (cd "$T/c" && python3 tools/weak_link_decl.py flags host) | grep -q _s2a_zz_hostlike'
ck "场合整词：make 侧 host 不含 s2a_zz_hostlike" '! mk host | grep -q _s2a_zz_hostlike'
old=$(cd "$T/c" && LC_ALL=C sed -n 's/.*弱链接\[[^]]*host[^]]*\]：\([A-Za-z0-9_]*\).*/\1/p' runtime/src/gfxmode.c)
ck "负对照：旧 make 规则（子串）会把 s2a_zz_hostlike 收进 host（收到：${old}）" 'grep -qx s2a_zz_hostlike <<< "$old"'
sed -i.bak '/弱链接\[myhost_probe\]/d' "$T/c/runtime/src/gfxmode.c"; rm -f "$T/c/runtime/src/gfxmode.c.bak"
# 系统库登记（11-19：NVN_TEST_WEAK 一行原先写死系统框架 / 库，谁加减都改这一行、支与支反复撞）：在用到它的源文件里登记「// 系统库[nvntest]：…」，
#   本工具一起输出、两处链接行（graphics/nvn/Makefile、runtime/build.mk）只调本工具。期望手写：
#   本仓库 nvntest 输出含 -lcompression 与 -framework VideoToolbox / CoreMedia / CoreVideo；make 侧 NVN_TEST_WEAK 也含；host 场合不带这几个；
#   撤掉 nvn_frame_rec.inc 的登记 → -lcompression 消失；在 hle_nvn.c 登记 -lz → 出现
py=$(cd "$T/c" && python3 tools/weak_link_decl.py flags nvntest)
ck "系统库：nvntest 含 -lcompression 与三个框架" '[[ " $py " == *" -lcompression "* && " $py " == *" -framework VideoToolbox "* && " $py " == *" -framework CoreMedia "* && " $py " == *" -framework CoreVideo "* ]]'
ck "系统库：host 场合不带它们" '! (cd "$T/c" && python3 tools/weak_link_decl.py flags host) | grep -qE -- "-lcompression|-framework"'
if [ "$(uname -s)" = Darwin ]; then   # NVN_TEST_WEAK 在 runtime/build.mk 的 Darwin 分支里定义，别的系统上本来就空（同上面 S2A_HOST_WEAK 的说明）
mkw=$(cd "$T/c" && make -s --no-print-directory -f - BUILD=$T/b s2a_print_nvn <<'EOF' 2>/dev/null
include runtime/build.mk
s2a_print_nvn:; @echo $(NVN_TEST_WEAK)
EOF
)
ck "系统库：runtime/build.mk 的 NVN_TEST_WEAK 也含 -lcompression 与 VideoToolbox" '[[ " $mkw " == *" -lcompression "* && " $mkw " == *" -framework VideoToolbox "* ]]'
fi
sed -i.bak '/系统库\[nvntest\]：-lcompression/d' "$T/c/graphics/nvn/gfx/nvn/nvn_frame_rec.inc"; rm -f "$T/c/graphics/nvn/gfx/nvn/nvn_frame_rec.inc.bak"
ck "系统库：撤掉登记 → -lcompression 消失" '! (cd "$T/c" && python3 tools/weak_link_decl.py flags nvntest) | grep -q -- "-lcompression"'
sed -i.bak '1a\
// 系统库[nvntest]：-lz（单测探针）' "$T/c/graphics/nvn/gfx/nvn/hle_nvn.c"; rm -f "$T/c/graphics/nvn/gfx/nvn/hle_nvn.c.bak"
ck "系统库：在 hle_nvn.c 登记 -lz → 出现" '(cd "$T/c" && python3 tools/weak_link_decl.py flags nvntest) | grep -q -- "-lz"'
# 弱引用核对（12-14：nvk_longframe_test 在 Linux 绿、macOS 链接红连着两次）：假 nm 给出一个产物的符号表，期望手写——
#   源码里有弱声明的与 crt 自带的不报；源码推不出的退出 1 并点名产物与符号；nm 失败不当成「没有弱引用」
cat > "$T/nm" <<'EOF'
#!/bin/bash
[ "$(basename "$1")" = broken ] && exit 1
echo "                 w __gmon_start__"; echo "                 w _ITM_registerTMCloneTable"; echo "0000000000001139 T main"; echo "                 U puts@GLIBC_2.2.5"
echo "                 w s2a_zz_weak_ok"; [ "$(basename "$1")" = bad ] && echo "                 w s2a_zz_weak_miss"; exit 0
EOF
chmod +x "$T/nm"; printf 'extern void s2a_zz_weak_ok(void) __attribute__((weak));\n' >> "$T/c/android/native/plat_android.c"
refs() { (cd "$T/c" && python3 tools/weak_link_decl.py refs androiddraw "$T/nm" "$@" 2>&1); }
o=$(refs good); r=$?
ck "弱引用核对：源码有弱声明的与 crt 自带的不报（rc=${r}：${o}）" '[ $r = 0 ] && [[ "$o" == *"扫 1 个产物，弱引用 1 个，不在放行集 0 处"* ]]'
o=$(refs good bad); r=$?
ck "弱引用核对：源码推不出的退出 1 并点名产物与符号（rc=${r}）" '[ $r = 1 ] && [[ "$o" == *"bad 弱引用 s2a_zz_weak_miss 不在 androiddraw 放行集"* && "$o" == *"不在放行集 1 处"* ]]'
o=$(refs broken); r=$?
ck "弱引用核对：nm 读不了要红（rc=${r}）" '[ $r != 0 ]'
# 12-22 合一：安卓 / 回放场合不再登记，放行集由源码弱声明推出（weak_decls / source_weak）。期望手写——
#   ① 推导认全各种写法、不认定义 / 注释 / 带初值的 / main；② 非苹果场合的登记 check 报红点名；
#   ③ 58f85ae3e9 那次（nvn_warm.c 新弱引用、没写登记）nvnwarm 放行集照样含它，删掉声明就没有（证明来自源码而非登记）；
#   ④ Darwin：回放源码里有弱声明的符号，探针程序按 flags replay 链得过、不带放行参数链接红；⑤ 别处：同一符号的强引用缺定义照样链接红
o=$(cd "$T/c" && python3 - <<'EOF'
import sys; sys.path.insert(0, "tools"); import weak_link_decl as w
src = r"""
#define OPT __attribute__((weak))
extern int a_fn(int) __attribute__((weak));
void b_fn(void (*)(int)) __attribute__((weak_import)), c_fn(void) __attribute__((weak));
extern unsigned long d_var __attribute__((weak)), e_var __attribute__((weak));
#pragma weak f_fn
OPT int g_fn(void);
static void use(void) { extern void h_fn(void) __attribute__((weak)); if (h_fn) h_fn(); }
__attribute__((weak)) int x_def(void) { return 0; }
int y_init __attribute__((weak)) = 3;
// extern int z_comment(void) __attribute__((weak));
/* extern int z_block(void) __attribute__((weak)); */
const char *z_str = "extern int z_strfn(void) __attribute__((weak));";
int main(void) __attribute__((weak));
int weak = 1;
"""
print(" ".join(sorted(w.weak_decls(src))))
EOF
)
ck "合一①：推导认全写法（读到：${o}）" '[ "$o" = "a_fn b_fn c_fn d_var e_var f_fn g_fn h_fn" ]'
printf '// 弱链接[replay]：s2a_zz_stale\n' >> "$T/c/graphics/nvn/replay/rp_draw.c"
o=$(cd "$T/c" && python3 tools/weak_link_decl.py check 2>&1); r=$?
ck "合一②：非苹果场合登记 check 退出 1 并点名（rc=${r}）" '[ $r = 1 ] && [[ "$o" == *"graphics/nvn/replay/rp_draw.c:"*"弱链接[replay]：s2a_zz_stale"* ]]'
sed -i.bak '/s2a_zz_stale/d' "$T/c/graphics/nvn/replay/rp_draw.c"; rm -f "$T/c/graphics/nvn/replay/rp_draw.c.bak"
ck "合一③：nvn_warm.c 的 s2a_capacity_pin_little 不登记也在 nvnwarm 放行集" '! grep -q "弱链接.*s2a_capacity_pin_little" "$T/c/android/native/nvn/nvn_warm.c" && (cd "$T/c" && python3 tools/weak_link_decl.py flags nvnwarm) | grep -q -- "${WU},_s2a_capacity_pin_little "'
for f in $(cd "$T/c" && git grep -l "extern void s2a_capacity_pin_little(void) __attribute__((weak));"); do
  sed -i.bak '/extern void s2a_capacity_pin_little(void) __attribute__((weak));/d' "$T/c/$f" && rm -f "$T/c/$f.bak"; done
ck "合一③负对照：删掉各处弱声明 → 放行集不再含它" '! (cd "$T/c" && python3 tools/weak_link_decl.py flags nvnwarm) | grep -q -- "_s2a_capacity_pin_little "'
printf 'extern int s2a_zz_wk(void) __attribute__((weak));\n' >> "$T/c/graphics/nvn/replay/rp_draw.c"
printf '#include <stdio.h>\nextern int s2a_zz_wk(void) __attribute__((weak));\nint main(void) { printf("%%d\\n", s2a_zz_wk ? s2a_zz_wk() : -1); return 0; }\n' > "$T/wk.c"
printf 'int s2a_zz_wk(void);\nint main(void) { return s2a_zz_wk(); }\n' > "$T/strong.c"
if [ "$(uname -s)" = Darwin ]; then
  read -r -a rw <<< "$(cd "$T/c" && python3 tools/weak_link_decl.py flags replay)"
  cc -o "$T/wk" "$T/wk.c" "${rw[@]}" > "$T/wk.log" 2>&1; r=$?
  ck "合一④：源码有弱声明 → 探针按 flags replay 链得过、跑出缺定义分支（rc=${r}）" '[ $r = 0 ] && [ "$("$T/wk")" = -1 ]'
  cc -o "$T/wk0" "$T/wk.c" > "$T/wk0.log" 2>&1; r=$?
  ck "合一④负对照：不带放行参数链接红（rc=${r}）" '[ $r != 0 ] && grep -q _s2a_zz_wk "$T/wk0.log"'
else
  cc -o "$T/strong" "$T/strong.c" > "$T/strong.log" 2>&1; r=$?
  ck "合一⑤：放行集里的符号若被强引用而缺定义，Linux 链接照样红（rc=${r}）" '[ $r != 0 ] && grep -q s2a_zz_wk "$T/strong.log"'
fi
[ $bad = 0 ] && echo "弱链接登记单测全过" || { echo "弱链接登记单测有不通"; exit 1; }
