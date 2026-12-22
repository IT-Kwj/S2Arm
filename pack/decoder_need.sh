# 抽取要不要游戏自带的解码器（Oodle / LZ5：在 Mac 宿主的工具模式里跑游戏自己的解压代码，要 build/s2arm-host 与改写后的模块 main.fixups.tsv，
#   见 translator/uepak.py oodle_host_find）。RomFS 里有下面任一种容器就要：
#   Unreal 包 .pak / .pkz / .utoc；id Tech 资源包 .resources（DOOM Eternal 的 gameresources*.resources 条目 Oodle 压缩，graphics/tools/shbake/idtech_idcl.py）。
#   Game Freak Trinity 包 .trpfs（0100F43008C44000 的 arc/data.trpfs：Oodle Mermaid，translator/shader_split.py trinity_shaders）。
#   11-07 质量线：原先只认 Unreal 三种，DOOM Eternal 在 Mac 本机出包时宿主没编、抽取又跑在改写之前（dfd90808c 依赖重排），两路抽取都是 0 支。
#   #470（0.2.3 / 0.2.4 Mac 包三次复现）：.trpfs 不在名单里，同一个机制——抽取抢在改写前、找不到改写模块，离线 0 支
#   判据只此一处：pack/stage_extract.sh（要不要编 Mac 宿主）与 pack/refresh.sh 快路（抽取等不等改写）都用它
S2A_DECODER_EXTS=".pak .pkz .utoc .resources .trpfs"
#   UE3 式包（12-17 #3288，0100F2200C984000 的 *.xxx）：扩展名五花八门（.xxx / .upk / .tfc / .psf），按文件头 + 压缩段链判（graphics/tools/shbake/ue3pkg.py need，只读段头）
#   Frostbite 数据卷 *.cas（12-21 #3315）：只有块链里真有 Oodle 块才要（同目录树也可能全是不压缩块），按块头判（graphics/tools/shbake/frostbite_cas.py need）
decoder_need() { "${PY:-python3}" "$1/graphics/nvn/tools/romfs_list.py" has-ext "$2" $S2A_DECODER_EXTS 2> /dev/null || "${PY:-python3}" "$1/graphics/tools/shbake/ue3pkg.py" need "$2" > /dev/null 2>&1 \
  || "${PY:-python3}" "$1/graphics/tools/shbake/frostbite_cas.py" need "$2" > /dev/null 2>&1; }   # $1 = 仓库根，$2 = RomFS 目录；要 → 退 0
