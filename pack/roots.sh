#!/bin/bash
# 版本化产物根：source pack/roots.sh 后用。判定与写法只在 pack/orch/roots.py 一份（三个平台同一实现），这里的函数只转调 pack/roots_cli.py
#   （12-21：原先 bash 与 Python 各一份，Mac 走 bash、Windows / Linux 走 Python，同一规则两处各改各的，#2896 一类差异）。
#   W=$(root_begin <款> <提交>)   新建 <根>/<款>@<提交>.tmp：从现行版本整目录克隆（APFS clonefile 不占新空间、秒级），出包只往 W 里写
#                                 ROOT_OWN_ROMFS=1：要改 RomFS 的阶段拿一份自己的真目录（提交时收进 RomFS 共享存储成新身份）
#                                 ROOT_RESEED=1：播种（pack/seed_root.sh）——现行的 RomFS 认不出时不克隆它，由播种重建（不阻断玩家）
#   root_cur_ok <款>              有现行且它的 RomFS 认得出 → 0；否则 stdout 一行原因、返回 1（一键出包据此重播种）
#   root_commit <款> <提交>       W.tmp → <款>@<提交>，再原子切现行（<款>@现行 是指针文件，pack/orch/current.py）。提交持 <根>/.<款>.commit.lock 串行；
#                                 现行在本阶段期间变了：声明了产物路径 ROOT_REPLAY="<相对路径或通配…>"（!<路径> = 套在里面的别的阶段产物，换完恢复成新现行的）
#                                 就重放到新现行再提交，否则报红中止、不切（10-19 两个出包阶段并发，后提交的把先提交的宽屏改写静默盖掉）
#   root_abort <款> <提交>        出包失败：删 W.tmp，现行不动
#   root_tag <款> <标签>          没用过的版本目录名（标签已占用就加 -2、-3…）
#   root_cur <款>                 现行版本的实际目录（读方一律先解析成实际目录再读）；顺手钉住它（修剪不删在读的版本）、回收（10 分钟节流）；
#                                 私有根（S2A_ROOTS=…/roots_priv/<名>）还没有现行时从共享现行起步。S2A_ROOT_CUR 设了就直接用它（只算键，pack/stage_keys.sh）
#   root_cur_in <产物根> <款>     只解析现行（老形式当场迁移成指针文件），不钉、不回收、不起步：只读的工具用它
#   root_gc <款>                  回收：修剪旧版（只留现行 + 上一版；精简模式 S2A_ROOTS_LEAN=1 只留现行）+ 清无主 RomFS 身份 + 死持有者 .tmp；
#                                 S2A_ROOT_GC_FORCE=1 越过 10 分钟节流（出包收尾，pack/refresh.sh tail_gc）
#   root_romfs_sweep [款…]        清 RomFS 共享存储里没有版本再指向的身份
#   root_stage_done <现行目录> <阶段> <键>   现行版本里记的该阶段键 = <键> 时返回 0；各阶段提交前写 .stage_<阶段>
# 共享根只代表 origin/main（10-20 维护者拍板）：往共享根开新版本前核本树 HEAD 在 origin/main 上、阶段相关目录干净、不比现行的来源提交旧，否则拒绝；
#   分支树用私有根 S2A_ROOTS=~/.s2arm/run/s2arm/roots_priv/<名>。RomFS 共享存储、钉、回收、重放的规则与来由见 pack/orch/roots.py。
S2A_ROOTS_SHARED=${S2A_ROOTS_SHARED:-${S2A_RUN_ROOT:-$HOME/.s2arm/run}/s2arm/roots}; S2A_ROOTS_PRIV=${S2A_ROOTS_PRIV:-${S2A_RUN_ROOT:-$HOME/.s2arm/run}/s2arm/roots_priv}   # 单测可覆盖
S2A_ROOTS=${S2A_ROOTS:-$S2A_ROOTS_SHARED}
_ROOTS_CLI=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/roots_cli.py   # source 时定下（函数被单测拷走重定义时 BASH_SOURCE 会变）
# 钉与 .root_pid 记调用脚本本身（$$：排道 + 烘焙全程活着），不记一闪而过的 Python 进程；阶段开关变量多是前缀赋值或未导出的 shell 变量，子 shell 里导出再起
_roots_cli() (
  export S2A_ROOTS S2A_ROOTS_SHARED S2A_ROOTS_PRIV ROOT_REPLAY ROOT_OWN_ROMFS ROOT_RESEED S2A_CONSUME S2A_ROOTS_LEAN S2A_ROMFS_SEAL S2A_ROOT_GC_FORCE S2A_ROOTS_NO_BOOT S2A_SHARD_LOG S2A_RESOURCE_KEY_ONCE_FILE
  S2A_ROOT_OWNER_PID=$$ exec python3 -B -I "$_ROOTS_CLI" "$@"   # 同原先 current.py / clonedir.py：系统 python3（S2A_PYTHON 是资源键等辅助脚本用的，单测会换成桩）
)
root_cur() { if [ -n "${S2A_ROOT_CUR:-}" ]; then echo "$S2A_ROOT_CUR"; else _roots_cli cur "${1:?款}"; fi; }   # 没有现行：不打印、返回 0（调用方判空）；查不了（产物根 Python 出错 / 没有 python3）非 0，不当「没有现行」
root_cur_in() { _roots_cli cur-in "${1:?产物根}" "${2:?款}"; }
root_cur_ok() { _roots_cli cur-ok "${1:?款}"; }
root_begin() { _roots_cli begin "${1:?款}" "${2:?提交}"; }
root_commit() { _roots_cli commit "${1:?款}" "${2:?提交}"; }
root_abort() { _roots_cli abort "${1:?款}" "${2:?提交}"; }
root_tag() { _roots_cli tag "${1:?款}" "${2:?标签}"; }
root_gc() { _roots_cli gc "${1:?款}"; return 0; }   # 回收是打扫：收不成不挡出包
root_romfs_sweep() { _roots_cli sweep "$@"; }
_root_shared() { _roots_cli shared; }   # S2A_ROOTS 是共享根（写守卫：解析失败也按共享算）
# 包身份专用（pack/ipa.sh：真 = 正式 io.s2arm.<款>，假 = 实验 io.s2arm-exp.<款>）：安全方向与写守卫相反——两边都解析成功且是同一路径才算共享（10-21）
_root_identity_shared() { _roots_cli identity; }
# macOS 保留 clonefile 复制；Linux 使用保留元数据的独立拷贝，错误直接上报。
_root_cp() {
  case $(uname -s) in
    Darwin) cp -c "$@" || return $? ;;
    Linux) cp -p "$@" || return $? ;;
    *) echo "【红】不支持的目录复制宿主" >&2; return 1 ;;
  esac
}
# Canonicalize existing and first-run paths without starting Python. Resolve
# symlink components before processing .., including links to absent targets.
_root_resolve_dir() (
  local pending=$1 resolved part candidate target links=0
  case $pending in /*) resolved=/;; *) resolved=$(pwd -P);; esac
  while [ -n "$pending" ]; do
    part=${pending%%/*}
    if [ "$part" = "$pending" ]; then pending=; else pending=${pending#*/}; fi
    case $part in ''|.) continue;; ..) resolved=${resolved%/*}; [ -n "$resolved" ] || resolved=/; continue;; esac
    candidate=${resolved%/}/$part
    if [ -L "$candidate" ]; then
      links=$((links + 1)); [ "$links" -le 40 ] || return 1
      target=$(readlink "$candidate") || return 1
      case $target in /*) resolved=/;; esac
      pending=$target${pending:+/$pending}
    else
      resolved=$candidate
    fi
  done
  printf '%s\n' "$resolved"
)
# 克隆会带上源目录的只读权限（d2r romfs/data），先给自己写权限再删。
# 软链本身只删链接：GNU chmod -R 会顺着命令行上的软链改到 RomFS 共享存储，把只读保护打开
# 删的同时有程序往里写系统文件（#369：游戏库在外置盘，访达往正在删的目录写 .DS_Store，rm 报 Directory not empty；同样的文件放内置盘就成功）：
#   rm 没删干净就只清系统自动生成的文件（名单同 pack/jobs/layout.py OS_JUNK / ._ 前缀，tests/os_junk_sync_test.sh 核一致）再删，最多 5 次；
#   最后一次 rm 的报错照常输出（_root_rm_red 按它报原因）
_ROOT_OS_JUNK=(".DS_Store" "desktop.ini" "Thumbs.db")
_root_rm() {
  [ -L "$1" ] && { rm -f "$1"; return; }; [ -e "$1" ] || return 0; chmod -R u+w "$1" 2>/dev/null
  local i n a=(); for n in "${_ROOT_OS_JUNK[@]}"; do a+=(-name "$n" -o); done; a+=(-name '._*')
  for i in 1 2 3 4; do rm -rf "$1" 2>/dev/null; [ -e "$1" ] || return 0; find "$1" -type f \( "${a[@]}" \) -delete 2>/dev/null; sleep 0.2; done
  rm -rf "$1"
}
# _root_rm_red <路径> [谁]：同 _root_rm；删不掉只打一行【红】（路径 + rm 报错条数 + 首条原因），rm 的逐文件报错不外漏，返回 1。
#   删产物根 / 它的克隆 / 临时副本的收尾点都走它（11-04 只出程序 pack/ipa.sh 的临时克隆 romfs 只读、裸 rm -rf 删不掉，逐文件报 Permission denied）
_root_rm_red() { local e; e=$(_root_rm "$1" 2>&1 > /dev/null | awk 'NR == 1 {f = $0} END {if (NR) print NR " 条报错，首条：" f}'); [ -e "$1" ] || [ -L "$1" ] || return 0; echo "【红】${2:+$2：}删不掉 ${1}（${e:-rm 没报原因}）"; return 1; }
# root_copy <说明> [cp 参数…]：拷文件 / 目录进产物根（只要内容到位、克隆只是省空间的那些地方用它）。先按宿主惯例克隆（_root_cp）；
#   macOS 上克隆不了（源和目标跨卷「clonefile failed: Cross-device link」、卷不支持克隆、扩展属性挡住）就 cp -X 普通复制一次，打一行【黄】带克隆原话。
#   递归（-R）克隆失败可能留下半份目标目录：先清掉再复制，免得把源目录嵌进目标。两次都失败 → 返回非 0，COPY_ERR = 两次的原话（调用方报红时带上）。
#   诊断 D-GHJC（追加内容）/ D-F9WY（宽屏布局覆盖）：游戏换了存放位置，缓存与现行不在同一卷，整单停。_root_cp 本身不改（要「克隆失败就返回非 0」的照旧直接用它）
root_copy() {
  local label=$1 dst=${!#} clone_err copy_err
  shift
  COPY_ERR=
  clone_err=$(_root_cp "$@" 2>&1) && return 0
  COPY_ERR=$clone_err
  [ "$(uname -s)" = Darwin ] || return 1
  if [ "$1" = -R ] && ! copy_err=$(_root_rm_red "$dst" 2>&1); then
    COPY_ERR="$clone_err / 清理克隆残留：$copy_err"
    return 1
  fi
  if copy_err=$(cp -X "$@" 2>&1 || exit $?); then
    echo "【黄】${G:-?} ${label}：克隆复制失败，已改用普通复制：$(printf '%s' "$clone_err" | tr '\n' ' ')"
    return 0
  fi
  COPY_ERR="$clone_err / 普通复制：$copy_err"
  return 1
}
# root_share <说明> <源文件> <目标>：不可变的游戏输入（RomFS 镜像 romfs.std）进产物根。一键出包 --consume（S2A_CONSUME=1：输出目录用完即弃，源在里面、
#   交付完整个删）下建指向源真实路径的绝对软链，各版本克隆时照抄软链（clonedir），整次出包只有解包那一份：手机盘没有块克隆，安卓 App 又建不了硬链接
#   （SELinux 拒 app_data_file 的 link，12-06 vivo 实测 Permission denied），原先每个版本整份实拷、峰值到原件 9.6 倍。没设照旧 root_copy（克隆 / 普通复制）
#   没设 --consume（Mac App 出 iPhone 包等）：克隆不了（exFAT / HFS+ / ext4 / 跨卷）同样软链、不整份复制，另写身份记录 .romfs.std.src，
#   每个阶段开工按它核一遍（pack/share_std.py；12-15 玩家 exFAT 上产物根每版整拷 16 GB、峰值多 3 份写满盘）
root_share() {
  local how
  if [ "${S2A_CONSUME:-0}" != 1 ]; then
    COPY_ERR=
    how=$(python3 "$(dirname "${BASH_SOURCE[0]}")/share_std.py" share "$2" "$3" 2>&1) || { COPY_ERR=$how; return 1; }
    [ "$how" = 软链 ] && echo "${G:-?} ${1}：存放位置不能克隆，romfs.std 只读引用解包那一份（软链，不另占空间）"
    return 0
  fi
  ln -s "$(cd -P "$(dirname "$2")" && pwd)/$(basename "$2")" "$3" || { COPY_ERR="建软链失败"; return 1; }
}
_root_lstart() { ps -o lstart= -p "$1" 2> /dev/null | awk '{$1 = $1} 1'; }   # 进程起始时间，空白规整（ps 行尾带空格，read 读回会去掉）
# 追加内容阶段记下的没解出的原始包（pack/stages/aoc.sh 写进 aoc.log 的「追加内容缺<TAB>文件名<TAB>原因」行）：
#   root_aoc_missing <产物根> → 文件名一行一个；root_aoc_note <产物根> → 出包完成行 / 登记说明后缀「；🟡 追加内容 <文件名> 未能解出，包内不含」（有几份写几份，没有则空）
root_aoc_missing() { LC_ALL=C awk -F'\t' '$1 == "追加内容缺" && $2 != "" {print $2}' "${1:?产物根}/aoc.log" 2> /dev/null; }
#   再加 aoc.tsv 里没解出数据的各份 DLC（文件数 -1 = 给的文件里没有它的数据，游戏里当没装；-2 = 数据在、解不开，第 6 列 why 说缺什么）：
#   「；🟡 追加内容 <标题号> 没解出数据：<原因>」（DLC-NODATA：原先整份解出就不提，玩家不知道哪份 DLC 缺、缺票据还是缺密钥）
root_aoc_note() {
  root_aoc_missing "$1" | while IFS= read -r f; do printf '；🟡 追加内容 %s 未能解出，包内不含' "$f"; done
  LC_ALL=C awk -F'\t' 'NR > 1 && $4 ~ /^-[0-9]+$/ {
    w = $6 != "" ? $6 : ($4 == "-2" ? "数据在原件里、解不开" : "选的文件里没有它的数据")
    printf "；🟡 追加内容 %s 没解出数据：%s%s", $2, w, ($4 == "-2" ? "" : "，游戏里当没装") }' "${1:?产物根}/aoc.tsv" 2> /dev/null
}
root_stage_done() {   # S2A_STAGE_KEYS=<文件>：只算键模式——记「阶段<TAB>键」后当作已是该键（阶段脚本随即退出，不出任何产物）
  if [ -n "${S2A_STAGE_KEYS:-}" ]; then printf '%s\t%s\n' "${2:?阶段}" "${3:?键}" >> "$S2A_STAGE_KEYS"; return 0; fi
  [ -n "${1:-}" ] && [ "$(cat "$1/.stage_${2:?阶段}" 2>/dev/null)" = "${3:?键}" ]; }
# root_has_direct <产物根>：现行有直连库——keys.tsv 非空，或离线 0 支的三种形态：OpenGL 只有 gl/gl_shaders.tsv 表头、Vulkan 只有 vk/vk_shaders.tsv 表头
#   （运行时生成 SPIR-V、出包不起局，11-05）、抽取缺口的运行时现编空库 runtime_only.txt。与 pack/stage_direct.sh「算出了库」同一口径
#   （11-05：原先只认 keys.tsv 非空，这三种都会被当成通用款去查管线归档 0 KB、登记闸门误红）
root_has_direct() { local d=${1:?根}/shaders/direct; [ -s "$d/keys.tsv" ] || [ -s "$d/gl/gl_shaders.tsv" ] || [ -s "$d/vk/vk_shaders.tsv" ] || [ -f "$d/runtime_only.txt" ]; }
