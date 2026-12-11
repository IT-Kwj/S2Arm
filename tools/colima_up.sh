#!/bin/bash
# 本机 colima 按需拉起（source 后调 s2a_colima_up）：用 colima 的门禁步起局前调它，虚拟机没起就起（约 30 秒），起好返回。
#   用法：source tools/colima_up.sh; s2a_colima_up → 0 起好（或本来就在跑）；75 环境未就绪（没有实例 default / 别人起了太久没起好，原因在 S2A_COLIMA_WHY）；
#        1 colima start 失败（S2A_COLIMA_WHY 带 rc）。调用方按自己的口径报（75 = 环境未就绪、不当分支红）。
#   为什么按需：colima 虚拟机固定 6 GB，Apple 虚拟化框架不把客户机释放的页还给宿主，常开就常年钉住宿主 6 GB 内存（12-09 本机可用内存因此掉到起跑线下）。
#     本机巡查在虚拟机闲置（没有容器、没有 colima / docker 客户端、最近一次调用本函数超过 15 分钟）时停掉它；要用的步在这里现起。
#   每次调用都刷新 ~/.colima/s2a-last-use（巡查据此判闲置：返回后到真正 docker run / colima ssh 之间的空档不会被误停）。
#   单实例锁 ~/.colima/s2a-start.lock.flock（tools/plock.sh 内核锁）：10-29 列车门禁、各线自检、人工重建同时 colima start，
#     共用 ~/Library/Caches/colima 里同一个 .downloading 镜像文件互相删改、SHA 校验失败，谁也起不来；别人在起就等它（≤ S2A_COLIMA_WAIT_S，缺省 300 秒）。
#   不建实例：没有实例 default 就返回 75——建一次要下载约 400 MB 系统镜像再装工具，远超门禁时限；在有代理的终端里跑 bash tools/colima_setup.sh 备好。
#   起已有实例不带 --cpu / --memory（12-10：原写死 4 核 / 6 GB，命令行盖掉实例自己的配置——门禁专用的 18 核机按需拉起又被压回 4 核，
#     两个用虚拟机的步同时跑互相挤到 300 秒无进展）；核数 / 内存由建实例时定（tools/colima_setup.sh，S2A_COLIMA_CPU / S2A_COLIMA_MEM_GB）或在实例配置里改
S2A_COLIMA_WHY=
s2a_colima_up() {
  local H=${COLIMA_HOME:-$HOME/.colima} w=0 p rc lp
  mkdir -p "$H" 2> /dev/null; touch "$H/s2a-last-use" 2> /dev/null
  colima status > /dev/null 2>&1 && return 0
  colima list 2> /dev/null | awk 'NR > 1 && $1 == "default" { f = 1 } END { exit !f }' ||
    { S2A_COLIMA_WHY="本机没有 colima 实例 default；建一次要下载约 400 MB 系统镜像，门禁不建。在有代理的终端里一条命令备好：bash tools/colima_setup.sh"; return 75; }
  source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/plock.sh"
  until plock_take "$H/s2a-start.lock.flock" 0; do rc=$?
    # 2 = 锁本身坏了（持锁小进程起不来 / 锁文件打不开），不是别人在起：当场报，不空等 S2A_COLIMA_WAIT_S
    [ $rc = 2 ] && { S2A_COLIMA_WHY="colima 单实例锁取不了（tools/plock.sh 返回 2）"; return 1; }
    p=$(plock_holder "$H/s2a-start.lock.flock")
    colima status > /dev/null 2>&1 && return 0
    [ $w -ge "${S2A_COLIMA_WAIT_S:-300}" ] && { S2A_COLIMA_WHY="别的进程（pid ${p:-?}）在起 / 停 colima，等了 $w 秒还没好"; return 75; }
    sleep 5; w=$((w + 5))
  done
  lp=$PLOCK_PID
  if colima status > /dev/null 2>&1; then rc=0; else echo "colima 没起，起它（aarch64）" >&2; colima start > /dev/null 2>&1; rc=$?; fi
  plock_release "$lp"
  touch "$H/s2a-last-use" 2> /dev/null
  [ $rc = 0 ] || { S2A_COLIMA_WHY="colima start 失败（rc=${rc}）"; return 1; }
}
