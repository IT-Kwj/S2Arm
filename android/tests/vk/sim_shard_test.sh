#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁：模拟机型档的分片（.github/workflows/android-vk.yml 的 matrix.shard × sim_tiers.sh --list）。不要 Vulkan，任何系统都能跑。期望手写：
# ① 各片合起来 =（基线 + profiles 里定义的每一档）×（主套件 + standalone/ 下每个独立夹具），一格不少、一格不重
# ② 负对照：名单里去掉一片、重复一片，① 的比对都要红
# ③ 写错的片名（旧写法 7/8、k 不小于 n）退 64，不当成「全跑」或「不跑」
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
ck "① $(wc -w <<< "$shards" | tr -d ' ') 片合起来 $(wc -l < "$T/got" | tr -d ' ') 格 = 期望 ${n} 格（$(wc -w <<< "$tiers" | tr -d ' ') 遍 × $((n / $(wc -w <<< "$tiers"))) 部分），不少不重" '[ "$n" -gt 0 ] && cmp -s "$T/want" "$T/got"'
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
[ $bad = 0 ] && echo "✓ sim_shard_test" || { echo "✗ sim_shard_test"; exit 1; }
