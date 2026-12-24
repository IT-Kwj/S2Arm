#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 门禁只看：android/tests/*_test.py android/test.sh android/tools/gate_keys.py
# android/tests 下要 Linux 宿主或 Vulkan 校验层 / lavapipe 的单测，缺环境一律退 75（环境未就绪，不判红），不抛异常退 1。
#   入队预检、手跑都会单独起这些文件，不一定经外层入口的环境检查；缺环境退 1 会被当成本支红（一个分支因此被撤回过）。
#   认法（不跑被测就定得下来）：
#     · 要校验层 / lavapipe：源码里出现 VkLayer_khronos_validation / lvp_icd / S2A_VK_LAYER_DIR / S2A_LAVAPIPE_ICD
#     · 要 Linux：源码里有「sys.platform / platform.system() != linux」判断，或 android/test.sh 里跑它的门禁步只在 Linux 块里
#   判法：把环境弄缺再跑一遍——S2A_VK_LAYER_DIR 指空目录、S2A_LAVAPIPE_ICD 指不存在的文件；本机不是 Linux 时「要 Linux」的也跑。
#     退 75 或 0（不靠这份环境也过 = 其实不需要）算对；别的退出码 / 超时 120 秒算违规，点名文件与退出码。
#     本机就是 Linux 时只「要 Linux」的那些缺不了环境，不跑（在 macOS 门禁上照判）
#   负对照：假仓库里一支缺校验层就 raise RuntimeError 的单测须被点名；同样认法下退 75 的、不需要环境退 0 的不点名
set -u; cd "$(dirname "$0")/.." || exit 1
python3 -B - <<'PY'
import glob, importlib.util, os, platform, re, subprocess, sys, tempfile

LAYER = re.compile(r'VkLayer_khronos_validation|lvp_icd|S2A_VK_LAYER_DIR|S2A_LAVAPIPE_ICD')
GUARD = re.compile(r'''(?:sys\.platform|platform\.system\(\))\s*!=\s*['"][Ll]inux['"]''')


def linux_only_steps(root):
    """android/test.sh 里只在 Linux 块跑的单测路径（按 android/tools/gate_keys.steps_plat 认平台块）"""
    gk, ts = os.path.join(root, 'android/tools/gate_keys.py'), os.path.join(root, 'android/test.sh')
    if not (os.path.isfile(gk) and os.path.isfile(ts)):
        return set()
    spec = importlib.util.spec_from_file_location('gate_keys_env75', gk)
    m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    plats = {}
    for _, c, pl in m.steps_plat(ts):
        for t in c.split():
            if re.fullmatch(r'android/tests/\S+_test\.py', t):
                plats.setdefault(t, set()).add(pl)
    return {t for t, p in plats.items() if p == {'Linux'}}


def scan(root, here):
    lin = linux_only_steps(root)
    bad, ran = [], []
    with tempfile.TemporaryDirectory(prefix='s2a-env75-') as td:
        env = dict(os.environ, S2A_VK_LAYER_DIR=os.path.join(td, 'no-layers'), S2A_LAVAPIPE_ICD=os.path.join(td, 'no-icd.json'))
        os.mkdir(env['S2A_VK_LAYER_DIR'])
        for p in sorted(glob.glob(os.path.join(root, 'android/tests/**/*_test.py'), recursive=True)):
            rel = os.path.relpath(p, root)
            src = open(p, encoding='utf-8', errors='replace').read()
            need = (['校验层'] if LAYER.search(src) else []) + (['Linux'] if GUARD.search(src) or rel in lin else [])
            if not need or (need == ['Linux'] and here == 'Linux'):
                continue
            try:
                rc = subprocess.run([sys.executable, '-B', rel], cwd=root, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120).returncode
            except subprocess.TimeoutExpired:
                rc = 'timeout'
            ran.append(f'{rel}={rc}')
            if rc not in (0, 75):
                bad.append(f'{rel}（要 {"/".join(need)}）缺环境退 {rc}，应退 75')
    return bad, ran


here = platform.system()
print('【负对照开始】')
with tempfile.TemporaryDirectory(prefix='s2a-env75-neg-') as fake:
    os.makedirs(os.path.join(fake, 'android/tests/vk'))
    w = lambda n, s: open(os.path.join(fake, 'android/tests', n), 'w').write(s)
    w('raise_test.py', "import os\nif not os.path.isfile(os.path.join(os.environ.get('S2A_VK_LAYER_DIR', ''), 'VkLayer_khronos_validation.json')):\n    raise RuntimeError('requires Khronos validation layer')\n")
    w('vk/ok75_test.py', "import os, sys\nif not os.path.isdir(os.environ.get('S2A_LAVAPIPE_ICD', '')):\n    print('环境未就绪：缺 lavapipe ICD'); sys.exit(75)\n")
    w('fake_env_test.py', "# 自己造假 lvp_icd.json 测检查本身\nimport sys\nsys.exit(0)\n")
    w('plain_test.py', "raise SystemExit(1)\n")   # 不要环境的单测：不归这里管
    nb, nr = scan(fake, here)
print('  点名：' + '；'.join(nb)); print('  跑了：' + ' '.join(nr))
neg = len(nb) == 1 and nb[0].startswith('android/tests/raise_test.py') and len(nr) == 3
print(('通' if neg else '不通') + ' 负对照：缺校验层 raise 的点名、退 75 / 退 0 的不点名、不要环境的不跑')
print('【负对照结束】')
bad, ran = scan('.', here)
print(f'本机 {here}：按认法跑了 {len(ran)} 支（{" ".join(ran)}）')
for b in bad:
    print('不通 ' + b)
ok = neg and not bad and ran
print('android/tests 缺环境退 75：' + ('全通' if ok else '有不通'))
sys.exit(0 if ok else 1)
PY
