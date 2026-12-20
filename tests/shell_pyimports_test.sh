#!/bin/bash
# 门禁只看：pack/shell/closure.py pack/stage_inputs/shell.tsv pack/*.py tools/*.py *Directory.Build.* *Directory.Packages.props *.csproj *.props *.targets services/nxaot.sh
# 壳输入表 Python import 闭包（pack/shell/closure.py pyimports，不出壳的静态核对，约 1 秒）：bash tests/shell_pyimports_test.sh
# 起因（11-06 维护者）：列车没有出壳这一步，#1586 让 pack/ship_ext.py 在模块顶层 import 新增的 tools/module_order.py、
#   没登记进 pack/stage_inputs/shell.tsv 就合进了 main，全线出壳红。这里在列车上就把这类漏登记拦下。
# 期望（按规则手写，不跑被测实现推）：临时 git 仓库，表里「入」pack/a.py
#   ① a.py 顶层 sys.path.insert 到 tools 后 import x（tools/x.py 没登记）→ 红，点名 tools/x.py
#   ② 表里加「入 tools/x.py」→ 绿
#   ③ x.py 顶层再 import y（tools/y.py 没登记）→ 红，点名 tools/y.py（递归）
#   ④ 函数里的延迟 import z（tools/z.py 没登记）→ 不算（出壳不一定走到），绿
#   ⑤ 「from pkg import m」：仓库根有目录包 pkg/m.py（已登记），pack/ 下另有同名 pkg.py（没登记）→ 按仓库根解析到 pkg/m.py，绿
#   ⑥ 真仓库：当前表下 0 个漏登记
#   MSBuild 隐式文件（12-06：仓根新加 Directory.Build.props 没登记，合入后全线出壳红）：表里「入」src/app/a.csproj
#   ⑦ 仓根 Directory.Build.props、src/Directory.Build.targets 都没登记 → 红，两份都点名
#   ⑧ 两份登记后 → 绿
#   ⑨ 只在没进壳的 other/ 下的 Directory.Build.props（other/b.csproj 不在表里）→ 不算，绿
#   工程点名文件（12-20：S2A.Dsh.csproj 的 Compile Include="../compiler/DeviceQuirks.cs" 没登记，夜间发版出壳红）：services/nxaot.sh 发布 services/aot/A.csproj，
#     A 用 $(RepoRoot)lib/L.csproj 引 L，L 用 Compile Include="../shared/X.cs" 编 X；表里整目录「入 compat」下另有壳不编的 compat/V.csproj 编 shared/Y.cs
#   ⑩ shared/X.cs 没登记 → 红、点名 shared/X.cs，不点名 shared/Y.cs（顺 ProjectReference 走、展开 $(RepoRoot)，不按表里目录扫）
#   ⑪ 登记 shared/X.cs 后 → 绿
set -u
H=$(cd "$(dirname "$0")/.." && pwd); C=$H/pack/shell/closure.py; T=$(mktemp -d); bad=0
trap 'rm -rf "$T"' EXIT
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
R=$T/r; mkdir -p "$R/pack/stage_inputs" "$R/tools" "$R/pkg"; git -C "$R" init -q
printf 'import sys\nfrom pathlib import Path\nsys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))\nimport x\n' > "$R/pack/a.py"
printf 'V = 1\n' > "$R/tools/x.py"; printf 'W = 1\n' > "$R/tools/y.py"; printf 'Z = 1\n' > "$R/tools/z.py"; printf 'M = 1\n' > "$R/pkg/m.py"; printf 'P = 1\n' > "$R/pack/pkg.py"
printf '入\tpack/a.py\n' > "$R/pack/stage_inputs/shell.tsv"
git -C "$R" add -A
o1=$(python3 "$C" pyimports "$R" 2>&1); r1=$?
ck "① 顶层 import 没登记的 tools/x.py → 红（rc=${r1}）" '[ $r1 = 1 ] && grep -q "tools/x.py" <<< "$o1"'
printf '入\tpack/a.py\n入\ttools/x.py\n' > "$R/pack/stage_inputs/shell.tsv"
o2=$(python3 "$C" pyimports "$R" 2>&1); r2=$?
ck "② 登记后 → 绿（rc=${r2}）" '[ $r2 = 0 ]'
printf 'import y\nV = 1\n' > "$R/tools/x.py"
o3=$(python3 "$C" pyimports "$R" 2>&1); r3=$?
ck "③ 递归：x 顶层 import 没登记的 y → 红点名 tools/y.py（rc=${r3}）" '[ $r3 = 1 ] && grep -q "tools/y.py" <<< "$o3" && ! grep -q "tools/x.py" <<< "$o3"'
printf 'V = 1\ndef f():\n    import z\n    return z\n' > "$R/tools/x.py"
o4=$(python3 "$C" pyimports "$R" 2>&1); r4=$?
ck "④ 函数里的延迟 import 不算 → 绿（rc=${r4}）" '[ $r4 = 0 ]'
printf 'import sys\nfrom pathlib import Path\nsys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))\nimport x\nfrom pkg import m\n' > "$R/pack/a.py"
printf '入\tpack/a.py\n入\ttools/x.py\n入\tpkg/m.py\n' > "$R/pack/stage_inputs/shell.tsv"
o5=$(python3 "$C" pyimports "$R" 2>&1); r5=$?
ck "⑤ from pkg import m 按仓库根目录包解析，不误认同目录 pack/pkg.py → 绿（rc=${r5}：${o5}）" '[ $r5 = 0 ]'
M=$T/m; mkdir -p "$M/pack/stage_inputs" "$M/src/app" "$M/other"; git -C "$M" init -q
printf '<Project/>\n' > "$M/src/app/a.csproj"; printf '<Project/>\n' > "$M/Directory.Build.props"; printf '<Project/>\n' > "$M/src/Directory.Build.targets"
git -C "$M" add -A; printf '入\tsrc/app/a.csproj\n' > "$M/pack/stage_inputs/shell.tsv"
o7=$(python3 "$C" pyimports "$M" 2>&1); r7=$?
ck "⑦ 往上两级的 Directory.Build.props / .targets 没登记 → 红、都点名（rc=${r7}）" '[ $r7 = 1 ] && grep -q "：Directory.Build.props" <<< "$o7" && grep -q "src/Directory.Build.targets" <<< "$o7"'
printf '入\tsrc/app/a.csproj\n入\tDirectory.Build.props\n入\tsrc/Directory.Build.targets\n' > "$M/pack/stage_inputs/shell.tsv"
o8=$(python3 "$C" pyimports "$M" 2>&1); r8=$?
ck "⑧ 登记后 → 绿（rc=${r8}）" '[ $r8 = 0 ]'
printf '<Project/>\n' > "$M/other/b.csproj"; printf '<Project/>\n' > "$M/other/Directory.Build.props"; git -C "$M" add -A
o9=$(python3 "$C" pyimports "$M" 2>&1); r9=$?
ck "⑨ 没进壳的工程旁边的 Directory.Build.props 不算 → 绿（rc=${r9}：${o9}）" '[ $r9 = 0 ]'
N=$T/n; mkdir -p "$N/pack/stage_inputs" "$N/services/aot" "$N/lib" "$N/shared" "$N/compat"; git -C "$N" init -q
printf '"$DN" publish "$ROOT/services/aot/A.csproj" -c Release\n' > "$N/services/nxaot.sh"
printf '<Project><ItemGroup><ProjectReference Include="$(RepoRoot)lib/L.csproj" /></ItemGroup></Project>\n' > "$N/services/aot/A.csproj"
printf '<Project><ItemGroup><Compile Include="../shared/X.cs" Link="X.cs" /></ItemGroup></Project>\n' > "$N/lib/L.csproj"
printf '<Project><ItemGroup><Compile Include="../shared/Y.cs" /></ItemGroup></Project>\n' > "$N/compat/V.csproj"
printf 'class X {}\n' > "$N/shared/X.cs"; printf 'class Y {}\n' > "$N/shared/Y.cs"; git -C "$N" add -A
printf '入\tservices\n入\tlib\n入\tcompat\n' > "$N/pack/stage_inputs/shell.tsv"
o10=$(python3 "$C" pyimports "$N" 2>&1); r10=$?
ck "⑩ 入口工程闭包里点名的 shared/X.cs 没登记 → 红、只点名它（rc=${r10}）" '[ $r10 = 1 ] && grep -q "shared/X.cs" <<< "$o10" && ! grep -q "shared/Y.cs" <<< "$o10"'
printf '入\tservices\n入\tlib\n入\tcompat\n入\tshared/X.cs\n' > "$N/pack/stage_inputs/shell.tsv"
o11=$(python3 "$C" pyimports "$N" 2>&1); r11=$?
ck "⑪ 登记后 → 绿（rc=${r11}：${o11}）" '[ $r11 = 0 ]'
o6=$(python3 "$C" pyimports "$H" 2>&1); r6=$?
ck "⑥ 真仓库当前表：${o6}" '[ $r6 = 0 ]'
[ $bad = 0 ] && echo "shell_pyimports 单测全过"; exit $bad
