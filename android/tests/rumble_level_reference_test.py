#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""震动强度档位（同 iOS S2ARumbleLevel）的安卓原生那一层，对参照核：
- 倍率表：android/native/phone_feedback_policy.h 的 gains 逐档 = 共用定义表 launchers/shared/game_settings.v1.json rumbleLevel.scale
  = ios/controller.m s2a_rumble_apply_settings 的 gains；档数、缺省档（2「标准」）也对这两处；
- 原生接线：phone_feedback.c 的手机马达与手柄马达两条下发都乘同一个档位倍率，JNI setRumbleLevel 在 NativeBridge 声明、在 phone_feedback.c 实现；
- 真跑：编 android/tests/phone_feedback_test.c（各档振幅、先乘后判停、乘后封顶、「标准」档与改动前逐个相同）。
负对照（各自红在点名那一项）：倍率表改一档；手机那一路不乘倍率；手柄那一路不乘倍率；换算里不乘倍率（真编真跑，红在各档振幅）。
没跑真机：各档手感、手柄马达由维护方在真机上验。
"""
from pathlib import Path
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
POLICY = 'android/native/phone_feedback_policy.h'
FEEDBACK = 'android/native/phone_feedback.c'
BRIDGE = 'android/app/src/main/java/org/s2arm/android/NativeBridge.java'
TABLE = 'launchers/shared/game_settings.v1.json'
IOS = 'ios/controller.m'


def read(rel):
    return (REPO / rel).read_text(encoding='utf-8')


def floats(text):
    return [float(x.rstrip('f')) for x in re.findall(r'-?[0-9]+(?:\.[0-9]+)?f?', text)]


def android_gains(policy):
    m = re.search(r'static const float gains\[S2A_ANDROID_RUMBLE_LEVELS\] = \{([^}]*)\};', policy)
    return floats(m.group(1)) if m else None


def shared_level(table):
    found = []

    def walk(o):
        if isinstance(o, dict):
            if o.get('id') == 'rumbleLevel':
                found.append(o)
            for v in o.values():
                walk(v)
        elif isinstance(o, list):
            for v in o:
                walk(v)
    walk(json.loads(table))
    return found[0] if found else None


def problems(sources):
    """返回不满足的项（空 = 全满足）。sources = {相对路径: 源码}。"""
    bad = []
    policy, feedback = sources[POLICY], sources[FEEDBACK]
    mine = android_gains(policy)
    entry = shared_level(sources[TABLE])
    m = re.search(r'static const float gains\[6\] = \{([^}]*)\};', sources[IOS])
    ios = floats(m.group(1)) if m else None
    shared = [float(entry['scale'][str(i)]) for i in range(len(entry['scale']))] if entry else None
    if mine is None or mine != shared:
        bad.append('Android gains = shared table rumbleLevel.scale')
    if mine is None or mine != ios:
        bad.append('Android gains = iOS s2a_rumble_apply_settings gains')
    levels = re.search(r'S2A_ANDROID_RUMBLE_LEVELS = (\d+)', policy)
    default = re.search(r'S2A_ANDROID_RUMBLE_LEVEL_DEFAULT = (\d+)', policy)
    if not entry or not levels or int(levels.group(1)) != len(entry['options']) or int(levels.group(1)) != len(mine or []):
        bad.append('level count = shared table options')
    if not entry or not default or default.group(1) != entry['default'] or (mine or [0, 0, 0])[int(default.group(1))] != 1.0:
        bad.append('default level = shared table default, gain 1')
    if 'void s2a_rumble_apply_settings(void) {' not in sources[IOS] or not re.search(r': 2;', sources[IOS][sources[IOS].find('void s2a_rumble_apply_settings(void) {'):][:600]):
        bad.append('iOS default level 2')
    gain_line = 'float gain = s2a_android_rumble_gain(atomic_load(&g_rumble_level));'
    if gain_line not in feedback:
        bad.append('feedback reads the level once per send')
    if 's2a_android_rumble_level(v, gain)' not in feedback:
        bad.append('phone motor scaled by the level')
    if 's2a_android_pad_rumble_key(v, gain)' not in feedback:
        bad.append('pad motors scaled by the level')
    if not re.search(r'Java_org_s2arm_android_NativeBridge_setRumbleLevel\(JNIEnv \*env, jclass bridge, jint level\)\s*\{[^}]*atomic_exchange\(&g_rumble_level', feedback, re.S):
        bad.append('JNI setRumbleLevel stores the level')
    if 'static native void setRumbleLevel(int level);' not in sources[BRIDGE]:
        bad.append('NativeBridge declares setRumbleLevel')
    return bad


def run_c(policy_text=None):
    """编真 phone_feedback_test.c 跑一遍；policy_text 给了就换成改过的头（负对照）。返回 (rc, 输出)。"""
    cc = os.environ.get('CC', 'cc')
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        inc = t / 'native'
        shutil.copytree(REPO / 'android/native', inc, ignore=shutil.ignore_patterns('*.c', '*.cpp', '*.S'))
        if policy_text is not None:
            (inc / 'phone_feedback_policy.h').write_text(policy_text, encoding='utf-8')
        exe = t / 'pf'
        build = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-I', str(inc), '-I', str(REPO / 'runtime/include'),
                                '-I', str(REPO / 'runtime/src'), str(REPO / 'android/tests/phone_feedback_test.c'),
                                str(REPO / 'runtime/src/phone_axes.c'), str(REPO / 'runtime/src/motion_pick.c'), '-o', str(exe), '-lm'],
                               capture_output=True, text=True)
        if build.returncode:
            return build.returncode, build.stdout + build.stderr
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        return r.returncode, r.stdout + r.stderr


SOURCES = [POLICY, FEEDBACK, BRIDGE, TABLE, IOS]


class RumbleLevelReferenceTest(unittest.TestCase):
    def test_tables_and_wiring(self):
        self.assertEqual(problems({k: read(k) for k in SOURCES}), [])

    def test_c(self):
        rc, out = run_c()
        self.assertEqual(rc, 0, out)
        self.assertIn('phone_feedback_test: ok', out)

    def test_negative_controls(self):
        print('【负对照开始】')
        sources = {k: read(k) for k in SOURCES}
        # 一：倍率表改一档（「较强」1.4 → 1.5）
        s = dict(sources)
        s[POLICY] = s[POLICY].replace('{0.35f, 0.7f, 1, 1.4f, 1.8f, 5}', '{0.35f, 0.7f, 1, 1.5f, 1.8f, 5}')
        self.assertNotEqual(s[POLICY], sources[POLICY])
        self.assertEqual(problems(s), ['Android gains = shared table rumbleLevel.scale', 'Android gains = iOS s2a_rumble_apply_settings gains'])
        print('负对照一（倍率表改一档）：红在「Android gains = shared table / iOS gains」')
        # 二：手机那一路不乘倍率
        s = dict(sources)
        s[FEEDBACK] = s[FEEDBACK].replace('s2a_android_rumble_level(v, gain)', 's2a_android_rumble_level(v, 1.0f)')
        self.assertEqual(problems(s), ['phone motor scaled by the level'])
        print('负对照二（手机那一路不乘）：红在「phone motor scaled by the level」')
        # 三：手柄那一路不乘倍率
        s = dict(sources)
        s[FEEDBACK] = s[FEEDBACK].replace('s2a_android_pad_rumble_key(v, gain)', 's2a_android_pad_rumble_key(v, 1.0f)')
        self.assertEqual(problems(s), ['pad motors scaled by the level'])
        print('负对照三（手柄那一路不乘）：红在「pad motors scaled by the level」')
        # 四：换算里不乘倍率（真编真跑 phone_feedback_test.c）
        broken = sources[POLICY].replace('    amp *= gain;\n', '    (void)gain;\n')
        self.assertNotEqual(broken, sources[POLICY])
        rc, out = run_c(broken)
        self.assertNotEqual(rc, 0)
        self.assertIn('s2a_android_rumble_level(v, s2a_android_rumble_gain(lv)) == want[lv]', out)
        print('负对照四（换算里不乘倍率）：真跑 phone_feedback_test 红在「各档振幅 want[lv]」')
        print('【负对照结束】')


if __name__ == '__main__':
    sys.exit(0 if unittest.main(exit=False, verbosity=1).result.wasSuccessful() else 1)
