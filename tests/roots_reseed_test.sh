#!/bin/bash
# 产物根·播种遇到认不出的 RomFS 镜像就重建（不阻断玩家）：bash tests/roots_reseed_test.sh（约 10 秒）
# 场景：桌面出安卓包交付后「腾 RomFS」——现行 romfs.std 换成指向共用解包的软链 + 身份记录（pack/jobs/build.py park_root_std、pack/img.py take_romfs），
#   下次出包靠 IMG 拷回（大小 / 修改时间设回原值）。拷不回时重新解包：启动器盘紧自动删别的款的解包（library.evict_extracts）、玩家删了解包 / 交付件、
#   解包换了位置。原先 Mac（pack/seed_root.sh → roots.sh root_begin）与 Windows / Linux（pack/orch/refresh.py seed → roots.py begin）
#   播种开工都先核现行的这条软链，核不过整单报红，玩家自己解不开。
# 期望（手写，不跑被测实现推导）：每种形态 × 两条播种路径——
#   正常拷回：rc 0、不打黄；解包删了重解 / 解包挪了位置 / 没有身份记录且目标不在：rc 0、恰好 1 行「RomFS 镜像认不出」黄字；
#   都是：现行换成新版本、romfs.std 与这次解包同字节、是软链时身份核得过、根下不留 .tmp；黄行里不夹【红】。
#   另：不是播种的开工（阶段，bash root_begin）遇到认不出的镜像照旧拒绝（rc 1），没有可信的 RomFS 不往下做
set -u; H=$(cd "$(dirname "$0")/.." && pwd); bad=0
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
for form in 正常拷回 解包删了重解 解包挪了位置 无记录且目标不在; do
  for path in mac py; do
    T=$(mktemp -d); export S2A_ROOTS=$T/roots S2A_ROOTS_SHARED=$T/noshared
    X=$T/extract; mkdir -p "$X/exefs"; printf m > "$X/exefs/main"; head -c 65536 /dev/urandom > "$X/romfs.std"
    bash "$H/pack/seed_root.sh" g s1 "$X" > "$T/s1.log" 2>&1 || { echo "不通 ${form} ${path} 首播失败：$(tail -1 "$T/s1.log")"; bad=1; continue; }
    cur=$(cd "$S2A_ROOTS" && cd -P "$(cat g@现行)" && pwd) || { echo "不通 ${form} ${path} 取不到现行"; bad=1; continue; }
    # 模拟交付后腾 RomFS（同 park_root_std）：现行 romfs.std → 指向解包那份的软链 + 身份记录（大小 + 修改时间）
    python3 - "$cur" "$X/romfs.std" <<'PY' || { echo "不通 ${form} ${path} 腾 RomFS 模拟失败"; bad=1; continue; }
import json, os, sys
v, std = sys.argv[1], os.path.realpath(sys.argv[2]); st = os.stat(std)
json.dump(dict(path=std, size=st.st_size, mtime_ns=st.st_mtime_ns), open(os.path.join(v, '.romfs.std.src'), 'w'))
os.chmod(v, 0o755); p = os.path.join(v, 'romfs.std'); os.chmod(p, 0o644); os.unlink(p); os.symlink(std, p)
PY
    case $form in
      解包删了重解) rm -rf "$X"; mkdir -p "$X/exefs"; printf m > "$X/exefs/main"; head -c 65536 /dev/urandom > "$X/romfs.std";;
      解包挪了位置) rm -rf "$X"; X=$T/x2; mkdir -p "$X/exefs"; printf m > "$X/exefs/main"; head -c 65536 /dev/urandom > "$X/romfs.std";;
      无记录且目标不在) rm -f "$cur/.romfs.std.src"; rm -rf "$X"; X=$T/x2; mkdir -p "$X/exefs"; printf m > "$X/exefs/main"; head -c 65536 /dev/urandom > "$X/romfs.std";;
    esac
    if [ "$form" != 正常拷回 ] && [ $path = mac ]; then
      (source "$H/pack/roots.sh"; root_begin g stage > /dev/null 2>&1); rs=$?
      ck "${form}：阶段开工（非播种）照旧拒绝 rc=${rs}（期望 1）、不留 .tmp" '[ $rs = 1 ] && [ ! -e "$S2A_ROOTS/g@stage.tmp" ]'
    fi
    if [ $path = mac ]; then
      bash "$H/pack/seed_root.sh" g s2 "$X" > "$T/s2.log" 2>&1; rc=$?
    else
      (cd "$H" || exit 1; S2A_DUAL=0 python3 -X utf8 -c 'import sys; from pathlib import Path; from pack.orch import refresh; from pack.orch.roots import Roots
refresh.seed(Roots(Path(sys.argv[1]), shared=False), "g", Path(sys.argv[2]))' "$S2A_ROOTS" "$X") > "$T/s2.log" 2>&1; rc=$?
    fi
    nc=$(cd "$S2A_ROOTS" && cd -P "$(cat g@现行)" && pwd)
    same=否; cmp -s "$nc/romfs.std" "$X/romfs.std" && same=是
    ok=否; (cd "$H" && python3 -c 'import os, sys; sys.path.insert(0, "pack"); import share_std; v = sys.argv[1]; p = os.path.join(v, "romfs.std"); sys.exit(0 if not os.path.islink(p) or not share_std.check(v) else 1)' "$nc") && ok=是
    y=$(grep -ac 'RomFS 镜像认不出' "$T/s2.log"); want=1; [ "$form" = 正常拷回 ] && want=0
    yr=$(grep -a 'RomFS 镜像认不出' "$T/s2.log" | grep -c '【红】')   # 黄行里不许夹【红】（按【红】摘红因的读者会当成失败）
    tmp=$(find "$S2A_ROOTS" -maxdepth 1 -name '*.tmp' | wc -l | tr -d ' ')
    ck "${form} ${path}：rc=${rc}、现行 ${nc##*/}（≠ 首播 ${cur##*/}）、同字节=${same}、认得出=${ok}、黄字 ${y} 行（期望 ${want}）、其中夹【红】${yr} 行（期望 0）、.tmp ${tmp} 个" \
      '[ $rc = 0 ] && [ "$nc" != "$cur" ] && [ $same = 是 ] && [ $ok = 是 ] && [ "$y" = "$want" ] && [ "$yr" = 0 ] && [ "$tmp" = 0 ]'
    [ $rc = 0 ] || tail -3 "$T/s2.log"
    chmod -R u+w "$T" 2> /dev/null; rm -rf "$T"
  done
done
[ $bad = 0 ] && echo "产物根播种重建 单测全过"; exit $bad
