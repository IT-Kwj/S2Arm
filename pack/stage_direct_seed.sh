#!/bin/bash
# 出包·直连管线种子表阶段：pack/stage_direct_seed.sh <款>（审计 #1534 P1-54 B3，照 pack/stage_direct_gk.sh 从直连库阶段拆出）
# 出 shaders/direct/pso_manifest.tsv（管线预建种子表，nvn_mtl.m warm_worker 起局后台预建）：来源 = 跑局知识快照的 seen.tsv（graphics/tools/direct/run_knowledge.py，
#   读 pso_seed/<程序号>/ 或 S2A_PSO_SOURCES），按直连库实际出成的键（shaders/direct/keys.tsv）滤，graphics/tools/direct/pso_seed.py 生成。只写这一张表，几秒。
# 为什么单独一段：种子表只决定首局预建哪些管线，不改任何着色器；跑一局只多几行 R 行时不该让直连库阶段整段重跑（原先种子来源根本不进键：知识变了、包里还是旧表）。
#   键 = 直连库阶段键 + seen.tsv 内容 + 生成代码（pack/stage_inputs/direct_seed.tsv「入」）；与现行 .stage_direct_seed 相同就跳过。快照随产物根留档（knowledge/seed/seen.tsv）。
# 种子表是锦上添花（审计 #1592 P1-100）：宿主缺这张表只是不预建（nvn_mtl.m warm_paths 打一行红、连本机 pso_user.tsv 也不预建），游戏照常跑、首遇现编。
#   生成失败（快照 / 量键长 / pso_seed.py 任一步）不再让整次刷新停（原先 exit 1 → pack/refresh.sh 停、这一次包不出）：打一行【黄】写明缺了什么，
#   现行没有种子表就放一张只有表头的空表（= 没有来源时的正常产物，宿主照常预建本机清单），不记本阶段键（下次刷新重试）、照常提交，退出 0
# 配置档维护过种子表的（direct_lib.json pso_seed=profile，直连库阶段原样带了）、Vulkan / OpenGL / 运行时现编空库（没有 pso_seed=gen）：不生成，跳过、现行不动。
#   安卓直连库（b-<链>-vk）同苹果记 pso_seed=gen、走这一段（12-16 起；原先安卓不进，零配置推导的占位空表原样随包，开局预热一直没料）。
# 种子来源 0 份（本机 pso_seed/ 没有、S2A_PSO_SOURCES 没设、云端也没取到）：表照常出（只有表头），末行另打【黄】「种子来源 0 份，开局预热无料」，不静默。
set -u
G=${1:?款}; H=$(cd "$(dirname "$0")" && pwd); R=$(cd "$H/.." && pwd); source "$H/roots.sh"; source "$H/stage_keyfiles.sh"; stage_deps_on || exit 1; SELF=$(cd "$(dirname "$0")" && pwd)/$(basename "$0")   # 实际读入进键（pack/stage_keyfiles.sh）
CUR=$(root_cur "$G"); [ -n "$CUR" ] || { echo "【红】$G 没有现行产物根"; exit 1; }
PY=${S2A_PYTHON:-${S2A_PY:-python3}}
MODE=$("$PY" -c 'import json,sys
try: print(json.load(open(sys.argv[1], encoding="utf-8")).get("pso_seed", ""))
except OSError: print("")' "$CUR/shaders/direct/direct_lib.json") || { echo "【红】$G 读不懂 shaders/direct/direct_lib.json"; exit 1; }
[ "$MODE" = gen ] || { echo "🟢 $G 种子表不用生成（$([ "$MODE" = profile ] && echo 配置档维护过、直连库阶段原样带了 || echo 没有要生成种子表的 NVN 直连库)），跳过"; exit 0; }
[ -f "$CUR/shaders/direct/keys.tsv" ] || { echo "【红】$G 直连库要生成种子表却没有 shaders/direct/keys.tsv"; exit 1; }
# soft <原因>：种子表出不来——现行里放空表（已有就留着）、不记键，照常提交、退出 0（W 未开时先开）
soft() {
  echo "【黄】$G 管线种子表这次没生成：$1；包照常出，缺的是首局管线预建（首遇现编），下次刷新重试；包里那张空表的表头记着同一原因"
  [ -n "${W:-}" ] || { TAG=$(root_tag "$G" "sd-fail"); W=$(root_begin "$G" "$TAG") || exit 1; }
  local D=$W/shaders/direct
  [ -f "$D/pso_manifest.tsv" ] || printf '# Prewarm seed list: empty (generation failed at packing time: %s); pipelines compile at their first use\n' "$(tr -d '\t\n' <<< "$1" | cut -c1-200)" > "$D/pso_manifest.tsv" || { root_abort "$G" "$TAG"; exit 1; }
  rm -f "$W/.stage_direct_seed" "$W/.stage_direct_seed.deps"
  ROOT_REPLAY='shaders/direct/pso_manifest.tsv knowledge/seed .stage_direct_seed .stage_direct_seed.deps' root_commit "$G" "$TAG" || exit 1
  exit 0
}
W=
KND=$(mktemp -d "${TMPDIR:-/tmp}/s2a_seed.XXXXXX") || { echo "【红】$G 建不了跑局知识快照的临时目录"; exit 1; }
trap 'rm -rf "$KND"' EXIT
"$PY" "$R/graphics/tools/direct/run_knowledge.py" "$KND/t" "$CUR" > "$KND/log" 2>&1 || soft "跑局知识快照出不来（graphics/tools/direct/run_knowledge.py：$(tail -1 "$KND/log" | cut -c1-200)）"
# zero_note：来源 0 份时在本段末行打【黄】（一键出包的汇总读末行）；份数取 run_knowledge.py 的汇总行「来源 N 份」
NSRC=$(sed -n 's/^跑局知识快照：来源 \([0-9][0-9]*\) 份.*/\1/p' "$KND/log" | tail -1)
zero_note() { [ "${NSRC:-}" = 0 ] && echo "【黄】$G 种子来源 0 份，开局预热无料（本机 pso_seed/ 没有这款、没设 S2A_PSO_SOURCES、云端也没取到）：包里种子表只有表头，首局管线全部首遇现编"; return 0; }
"$PY" "$R/graphics/tools/direct/pso_seed.py" --m-rows "$KND/t/m.tsv" "$CUR" >> "$KND/log" 2>&1 || { : > "$KND/t/m.tsv"; echo "【黄】$G 网格行取不出来，这次种子表不带（$(tail -1 "$KND/log" | cut -c1-200)）"; }
KT=$(stage_files_key direct_seed "$R") || exit 1   # 生成代码键：pack/stage_inputs/direct_seed.tsv「入」的文件（pso_seed.py、管线键布局、本脚本）
K=$(printf '%s\n%s\n%s\n' "$(cat "$CUR/.stage_direct" 2> /dev/null)" "$(cat "$KND/t/seen.tsv" "$KND/t/m.tsv" | shasum -a 256 | cut -c1-64)" "$KT" | shasum -a 256 | cut -c1-16)
KB=$K; K=$(stage_deps_key "$CUR" direct_seed "$KB" "$SELF") || exit 1
root_stage_done "$CUR" direct_seed "$K" && { echo "🟢 $G 现行已是管线种子表 ${K}，跳过"; zero_note; exit 0; }
TAG=$(root_tag "$G" "sd-${K:0:8}"); W=$(root_begin "$G" "$TAG") || exit 1
SK=$("$PY" "$R/graphics/tools/direct/pso_layout.py" skey-size) || soft "量不出管线键字节数（graphics/tools/direct/pso_layout.py）"
rm -rf "$W/knowledge/seed"; mkdir -p "$W/knowledge/seed" && cp "$KND/t/seen.tsv" "$KND/t/m.tsv" "$W/knowledge/seed/" || { echo "【红】$G 跑局知识快照拷不进工作根"; root_abort "$G" "$TAG"; exit 1; }
D=$W/shaders/direct
# pso_seed.py 的第三个参数（着色器表）只为调用口径保留、不读
GEN=$("$PY" "$R/graphics/tools/direct/pso_seed.py" "$D/pso_manifest.tsv" "$D/keys.tsv" "$D/shader_map.tsv" "$SK" "$W/knowledge/seed/seen.tsv" 2>&1) || soft "pso_seed.py 失败：$(tail -1 <<< "$GEN" | cut -c1-200)"
stage_deps_save "$W" direct_seed "$KB" "$SELF" > "$W/.stage_direct_seed" || { root_abort "$G" "$TAG"; exit 1; }
ROOT_REPLAY='shaders/direct/pso_manifest.tsv knowledge/seed .stage_direct_seed .stage_direct_seed.deps' root_commit "$G" "$TAG" || exit 1
echo "🟢 $G ${GEN%%；*}（现行 → $(basename "$(root_cur "$G")")）"
zero_note
