#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""buf_pre_mutation_test 缺环境变量时一开头说清并退 75，不再跑出像真红的「expected assertion absent」。

期望（不跑被测实现就能写下）：
① 两个变量都不设 → rc 75，输出点名 S2A_LAVAPIPE_ICD 与 S2A_VK_LAYER_DIR、指向门禁入口；不含「expected assertion absent」。
② ICD 指向不存在的文件、层目录合法 → rc 75，只点名 S2A_LAVAPIPE_ICD 且说「不存在」。
③ 两个都指向合法的临时文件 / 目录 → env_missing() 返回空表。
④ 负对照：把开头的检查去掉（if miss: → if False:），两个变量都不设 → 输出含「expected assertion absent」、rc 不是 75（即原先的假红）。
"""
import importlib.util, os, re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SUT = ROOT / "android/tests/vk/buf_pre_mutation_test.py"
bad = 0
def ck(what, ok):
    global bad
    print(("✓ " if ok else "✗ ") + what); bad += not ok

def run(path, env_extra, drop=("S2A_LAVAPIPE_ICD", "S2A_VK_LAYER_DIR")):
    env = {k: v for k, v in os.environ.items() if k not in drop}; env.update(env_extra)
    r = subprocess.run([sys.executable, str(path)], cwd=ROOT, env=env, capture_output=True, text=True, timeout=600)
    return r.returncode, r.stdout + r.stderr

with tempfile.TemporaryDirectory() as td:
    t = Path(td); icd = t / "lvp_icd.json"; icd.write_text("{}"); lay = t / "layers"; lay.mkdir(); (lay / "VkLayer_khronos_validation.json").write_text("{}")
    rc, out = run(SUT, {})
    ck(f"① 都不设：rc 期望 75 读到 {rc}", rc == 75)
    ck("① 点名两个变量并指向门禁入口", "S2A_LAVAPIPE_ICD" in out and "S2A_VK_LAYER_DIR" in out and "tests/android_vk_extra_test.sh" in out)
    ck("① 不含 expected assertion absent", "expected assertion absent" not in out)
    rc, out = run(SUT, {"S2A_LAVAPIPE_ICD": str(t / "nope.json"), "S2A_VK_LAYER_DIR": str(lay)})
    ck(f"② ICD 不存在：rc 期望 75 读到 {rc}", rc == 75)
    ck("② 只点名 ICD 且说不存在", "S2A_LAVAPIPE_ICD" in out and "不存在" in out and "S2A_VK_LAYER_DIR（" not in out)
    spec = importlib.util.spec_from_file_location("bpm", SUT); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    old = dict(os.environ); os.environ["S2A_LAVAPIPE_ICD"] = str(icd); os.environ["S2A_VK_LAYER_DIR"] = str(lay)
    try: ck(f"③ 都合法：env_missing() 期望 [] 读到 {m.env_missing()}", m.env_missing() == [])
    finally: os.environ.clear(); os.environ.update(old)
    print("【负对照开始】", flush=True)
    src = SUT.read_text()
    mut, n = re.subn(r"\n    if miss:\n", "\n    if False:\n", src)
    mut = mut.replace("ROOT = Path(__file__).resolve().parents[3]", f"ROOT = Path({str(ROOT)!r})", 1)
    mp = t / "mutant.py"; mp.write_text(mut)
    rc, out = run(mp, {}) if n == 1 else (None, "")
    ck(f"④ 负对照：去掉检查 → 原先的假红（rc={rc}，含 expected assertion absent={'expected assertion absent' in out}）",
       n == 1 and rc not in (0, 75) and "expected assertion absent" in out)
    print("【负对照结束】", flush=True)
print("全部通过" if not bad else f"有 {bad} 项红")
sys.exit(1 if bad else 0)
