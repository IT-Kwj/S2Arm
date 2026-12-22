#!/bin/bash
# 门禁覆盖：android/cs/video/AndroidVideo.cs platform/apple/cs/video/AppleVideo.cs ohos/cs/OhosGameRuntime.cs compat/tree/src/Ryujinx.Graphics.Nvdec/S2AVideoDecoders.cs tests/video_register_test.sh
# 视频解码器登记（静态核源码，约 0.1 秒）：每个平台的启动代码都必须登记 H.264 与 VP8 工厂（S2AVideoDecoders.H264 / .Vp8）。
#   没登记时 Nvdec 落到 Unavailable、一帧不写，视频画面是全零 YUV（整屏绿）或没初始化的内存（噪点）；VP8 没有托管退路。
#   11-29 鸿蒙漏登记 H.264、12-21 鸿蒙漏登记 VP8（标题背景是 VP8 视频的款整屏绿 / 噪点），各让玩家先撞上。
#   VP9 不在表里：没登记走托管软解，画面对。注释掉的登记不算。
# 负对照（每次都跑）：三端各删掉 VP8 那行 → 必须点名缺哪一端；注释掉 → 同样点名。
set -eu
R=$(cd "$(dirname "$0")/.." && pwd -P)
python3 - "$R" <<'PY'
import re, sys
from pathlib import Path
root = Path(sys.argv[1])
PLAT = {'安卓': 'android/cs/video/AndroidVideo.cs', '苹果': 'platform/apple/cs/video/AppleVideo.cs', '鸿蒙': 'ohos/cs/OhosGameRuntime.cs'}
NEED = ('H264', 'Vp8')

def missing(src):
    code = '\n'.join(re.sub(r'//.*', '', l) for l in src.splitlines())
    return [k for k in NEED if not re.search(rf'S2AVideoDecoders\.{k}\s*=\s*static\s*\(\)\s*=>', code)]

src = {p: (root / f).read_text(encoding='utf-8') for p, f in PLAT.items()}
bad = [f'{p} 缺 {k}（{PLAT[p]}）' for p in PLAT for k in missing(src[p])]
for b in bad: print(f'🔴 视频解码器没登记：{b}')
print('【负对照开始】三端各删掉 / 注释掉 VP8 登记，应点名缺 Vp8')
neg = 0
for p, s in src.items():
    cut = '\n'.join(l for l in s.splitlines() if 'S2AVideoDecoders.Vp8' not in l)
    neg += missing(cut) != ['Vp8']
    com = re.sub(r'^(\s*)((?:\S+\.)?S2AVideoDecoders\.Vp8\s*=)', r'\1// \2', s, flags=re.M)
    neg += com == s or missing(com) != ['Vp8']
if neg: print(f'🔴 负对照没抓到 {neg} 处（删行 / 注释掉 VP8 登记应点名）')
print('【负对照结束】')
if bad or neg: sys.exit(1)
print(f'视频解码器登记：{len(PLAT)} 端 × {len(NEED)} 种全登记；负对照 {2 * len(PLAT)} 处全抓到')
PY
