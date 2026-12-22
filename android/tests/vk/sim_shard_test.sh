#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁：模拟机型档的分片（.github/workflows/android-vk.yml 的 matrix.shard × sim_tiers.sh --list）。不要 Vulkan，任何系统都能跑。期望手写：
# ① 各片合起来 =（基线 + profiles 里定义的每一档）×（主套件 + standalone/ 下每个独立夹具），一格不少、一格不重
# ② 负对照：名单里去掉一片、重复一片，① 的比对都要红
# ③ 写错的片名（旧写法 7/8、k 不小于 n）退 64，不当成「全跑」或「不跑」
# ④ 独立夹具凡自己设了校验层的，最后一次设完之后都引了 profile_env.sh，否则模拟层被盖掉、15 档等于把基线重跑 15 遍（12-13：79 个全漏）；负对照：删掉引用、引在前面都要点名
set -u
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/../../.." && pwd)
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; bad=0
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
shards=$(sed -n 's/^ *shard: \[\(.*\)\]$/\1/p' "$repo/.github/workflows/android-vk.yml" | tr -d ' ' | tr ',' ' ')
# 期望表不经 sim_tiers / run.sh：档名从 profiles 的 json 取，夹具从目录取
tiers="基线 $(grep -o '"VP_S2A_SIM_[a-z0-9_]*"' "$here/profiles/s2a_sim_tiers.json" | tr -d '"' | sed 's/^VP_S2A_SIM_//' | sort -u | tr '\n' ' ')"
for t in $tiers; do echo "$t main"; for f in "$here"/standalone/*.sh; do f=${f##*/}; echo "$t ${f%.sh}"; done; done | sort > "$T/want"
cover() { local s; for s in "$@"; do S2A_SIM_SHARD=$s bash "$here/sim_tiers.sh" --list || echo "坏片 $s"; done | sort; }
cover $shards > "$T/got"
n=$(wc -l < "$T/want" | tr -d ' ')
ck "① $(wc -w <<< "$shards" | tr -d ' ') 片合起来 $(wc -l < "$T/got" | tr -d ' ') 格 = 期望 ${n} 格（$(wc -w <<< "$tiers" | tr -d ' ') 遍 × $(($(ls "$here"/standalone/*.sh | wc -l) + 1)) 部分，负对照档只跑主套件），不少不重" '[ "$n" -gt 0 ] && cmp -s "$T/want" "$T/got"'
diff "$T/want" "$T/got" | head -10
echo '【负对照开始】'
cover ${shards% *} > "$T/miss"; cover $shards "${shards##* }" > "$T/dup"
echo "少一片：$(diff "$T/want" "$T/miss" | grep -c '^<') 格缺；重一片：$(diff "$T/want" "$T/dup" | grep -c '^>') 格多"
echo '【负对照结束】'
ck "② 负对照：少一片 / 重一片都对不上" '! cmp -s "$T/want" "$T/miss" && ! cmp -s "$T/want" "$T/dup"'
for s in 7/8 main-3of3 fixtures-5of5; do
    o=$(S2A_SIM_SHARD=$s bash "$here/sim_tiers.sh" --list 2>/dev/null); r=$?
    ck "③ 片名 ${s}：退 ${r}、不列东西" '[ $r = 64 ] && [ -z "$o" ]'
done
# 列出自设校验层的夹具里没在其后引 profile_env.sh 的；第一行是自设校验层的个数
unsim() { awk 'FNR==1{ if (f && s && !ok) print f; f=FILENAME; s=ok=0 } /VK_(INSTANCE_LAYERS|LAYER_PATH)=/{ if (!s) n++; s=1; ok=0 } /^ *\. .*\/profile_env\.sh"$/{ ok=1 } END{ if (s && !ok) print f; print "n=" n+0 }' "$@"; }
got=$(unsim "$here"/standalone/*.sh); cnt=${got##*n=}; miss=$(grep -v '^n=' <<< "$got")
ck "④ 自设校验层的独立夹具 ${cnt} 个，模拟层全接上；漏的：${miss:-无}" '[ "$cnt" -gt 0 ] && [ -z "$miss" ]'
one=$(grep -l 'profile_env.sh' "$here"/standalone/*.sh | head -1)
grep -v 'profile_env.sh' "$one" > "$T/gone.sh"; { grep 'profile_env.sh' "$one"; cat "$T/gone.sh"; } > "$T/early.sh"
ck "④ 负对照：删掉引用、引在设层之前都被点名" '[ "$(unsim "$T/gone.sh" "$T/early.sh" | grep -c "^$T")" = 2 ]'
# 夹具头的「不适用」声明：档名要真有、原因不能空（写错档名就等于没声明，那档会红）
na=$(grep -hE '^# 模拟档不适用' "$here"/standalone/*.sh); badna=$(while IFS= read -r l; do
    [[ "$l" =~ ^\#\ 模拟档不适用\ ([a-z0-9_]+)：.+ ]] && case " $tiers " in (*" ${BASH_REMATCH[1]} "*) continue ;; esac; echo "$l"; done <<< "$na")
ck "⑤ 不适用声明 $(grep -c . <<< "$na") 条，档名和原因都写对；坏的：${badna:-无}" '[ -z "$badna" ]'
# 门禁的九步（12-14 拆：主套件 + 独立夹具 8 份）：各自真交给 run.sh 的 S2A_VK_PART 合起来 = 整个默认档；九份「门禁只看」一字不差，改一份漏一份就红
part() { (cd "$T" && rm -rf gate && mkdir -p gate/tests gate/android/tests/vk && cp "$repo/tests/android_vk_test.sh" "$repo"/tests/android_vk_fixtures[0-7]_test.sh gate/tests/ &&
    printf 'echo "$S2A_VK_PART"\n' > gate/android/tests/vk/run.sh && env -u S2A_VK_PART -u S2A_ANDROID_VK_REMOTE bash "gate/tests/$1"); }
parts="$(part android_vk_test.sh)"; for k in 0 1 2 3 4 5 6 7; do parts="$parts $(part android_vk_fixtures${k}_test.sh)"; done
for s in $parts; do S2A_VK_PART=$s bash "$here/run.sh" --list; done | sort > "$T/two"; env -u S2A_VK_PART bash "$here/run.sh" --list | sort > "$T/all"
ck "⑥ 门禁九步（${parts}）合起来 $(wc -l < "$T/two" | tr -d ' ') 项 = 整个默认档 $(wc -l < "$T/all" | tr -d ' ') 项" '[ -s "$T/all" ] && cmp -s "$T/two" "$T/all"'
only() { grep -m1 '^# 门禁只看：' "$1"; }
for k in 0 1 2 3 4 5 6 7; do
    ck "⑥ 夹具第 ${k} 份与主套件的「门禁只看」相同" '[ -n "$(only "$repo/tests/android_vk_test.sh")" ] && [ "$(only "$repo/tests/android_vk_test.sh")" = "$(only "$repo/tests/android_vk_fixtures'"${k}"'_test.sh")" ]'
done
# ⑦ fixtures 各份按用时表算的负载：最重一份 ≤ 平均 × 1.25（12-17 按序号分时一份占全部一半、撞 40 分钟）。
#    期望只由用时表与份数定：负载 = 该份夹具在 fixture_times.tsv 里该列秒数之和（表里没有的按 0 计，只会让偏差显小）。
#    两种条件各核一遍（12-22）：模拟档（设 S2A_SIM_TIER，第 2 列，≤ 125%）与门禁 / 基线（不设，第 3 列）；门禁按单步上限掐，
#    门禁列要 ≤ 110%：一百多个夹具按最长先放装箱应近 100%，门禁误用模拟档列装箱时按基线算 123%（撤改负控：run.sh col 恒为 2 → 红）
nfx=$(sed -n 's/^ *shard: \[\(.*\)\]$/\1/p' "$repo/.github/workflows/android-vk.yml" | tr ',' '\n' | grep -c 'fixtures-')
load() { awk -F '\t' -v c="$1" 'NR==FNR { if ($0 !~ /^#/) t[$1] = $c; next } { s += t[$1] } END { print s + 0 }' "$here/fixture_times.tsv" -; }
skew() { awk '{ m = 0; s = 0; for (i = 1; i <= NF; i++) { s += $i; if ($i > m) m = $i } printf "%d", (s ? m * 100 * NF / s : 0) }' <<< "$1"; }   # 最重一份 / 平均 × 100
loads=$(for k in $(seq 0 $((nfx - 1))); do S2A_SIM_TIER=no_bc S2A_VK_PART=fixtures:$k/$nfx bash "$here/run.sh" --list | load 2; done | tr '\n' ' ')
ck "⑦ 模拟档 fixtures ${nfx} 份负载（秒/档，第 2 列）${loads}：最重 / 平均 = $(skew "$loads")% ≤ 125%" '[ "$(skew "$loads")" -le 125 ]'
gloads=$(for k in $(seq 0 $((nfx - 1))); do env -u S2A_SIM_TIER S2A_VK_PART=fixtures:$k/$nfx bash "$here/run.sh" --list | load 3; done | tr '\n' ' ')
ck "⑦ 门禁 / 基线 fixtures ${nfx} 份负载（秒，第 3 列）${gloads}：最重 / 平均 = $(skew "$gloads")% ≤ 110%" '[ "$(skew "$gloads")" -le 110 ]'
# 负对照：按旧规则（序号 % n）分，同一张表下最重一份远超 125%
old=$(i=0; for f in "$here"/standalone/*.sh; do b=${f##*/}; echo "$((i % nfx)) ${b%.sh}"; i=$((i + 1)); done)
oldloads=$(for k in $(seq 0 $((nfx - 1))); do awk -v k=$k '$1 == k { print $2 }' <<< "$old" | load 2; done | tr '\n' ' ')
echo '【负对照开始】'; echo "按序号分的负载：${oldloads}（最重 / 平均 = $(skew "$oldloads")%）"; echo '【负对照结束】'
ck "⑦ 负对照：按序号 % n 分的最重 / 平均 > 125%" '[ "$(skew "$oldloads")" -gt 125 ]'
[ $bad = 0 ] && echo "✓ sim_shard_test" || { echo "✗ sim_shard_test"; exit 1; }
