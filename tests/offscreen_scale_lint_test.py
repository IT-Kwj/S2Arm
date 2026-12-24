# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""离屏出图一律固定倍率：仓里直接调 bitmapImageRepForCachingDisplay 的代码就红。

bitmapImageRepForCachingDisplay 按主屏倍率出位图：Retina 屏 2×、普通屏 1×。同一个用例在门禁机拔掉外接屏后像素只剩四分之一，
按像素数下的判据跟着变红（12-23 testDetailAreaStates 墨量 47 / 89，要 >100）。屏幕插拔不能改变测试结果，
所以离屏出图统一走固定 2× 的助手：Swift 用 TestPixels.render，shell 包用 renderOffscreen，ObjC 用 s2a_render_offscreen。

只有两类地方准许直接调：上面三个助手本身；产品代码给真实窗口截图（s2armctl 截图给人看，倍率本来就该跟屏幕走）。
"""
import pathlib
import re
import subprocess
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
CALL = re.compile(r"bitmapImageRepForCachingDisplay")
CODE = (".swift", ".m", ".mm", ".h", ".c")
ALLOWED = {
    "launchers/macos/frontend/Tests/TestPixels/TestPixels.swift": "Swift 测试助手（文档注释里提到这个名字）",
    "shell/Tests/S2ArmShellHostTests/OffscreenRender.swift": "shell 包测试助手（文档注释）",
    "macos/tests/offscreen_render.h": "ObjC 测试助手（文档注释）",
    "launchers/macos/Sources/S2ArmLauncher/ControlServer.swift": "产品：给真实窗口截图，倍率随屏幕",
    "launchers/macos/frontend/Sources/NX2Apple/S2ArmControl.swift": "产品：给真实窗口截图，倍率随屏幕",
}


def offenders(paths):
    """paths：仓内相对路径 → 文本；回直接调用的「路径:行号」"""
    hits = []
    for rel, text in sorted(paths.items()):
        if not rel.endswith(CODE) or rel in ALLOWED:
            continue
        for n, line in enumerate(text.splitlines(), 1):
            if CALL.search(line):
                hits.append(f"{rel}:{n}")
    return hits


def tracked():
    out = subprocess.run(["git", "-C", str(ROOT), "ls-files", "-z"], check=True, capture_output=True).stdout.decode()
    files = {}
    for rel in filter(None, out.split("\0")):
        if rel.endswith(CODE):
            p = ROOT / rel
            if p.is_file():
                files[rel] = p.read_text(encoding="utf-8", errors="replace")
    return files


class OffscreenFixedScaleTest(unittest.TestCase):
    def test_repo_has_no_direct_screen_scale_render(self):
        files = tracked()
        self.assertGreater(len(files), 1000, "扫到的代码文件太少，git ls-files 没取到仓库")
        hits = offenders(files)
        self.assertEqual(hits, [], "这些地方直接调了 bitmapImageRepForCachingDisplay（倍率随主屏，拔插屏幕会改变读数），"
                                   "改走 TestPixels.render / renderOffscreen / s2a_render_offscreen：\n" + "\n".join(hits))

    def test_allowlist_still_exists(self):
        # 准许名单里的文件挪走 / 改名后名单要跟着改，别留下失效条目
        for rel in ALLOWED:
            self.assertTrue((ROOT / rel).is_file(), f"准许名单里的 {rel} 不存在了")

    def test_scanner_catches_swift_and_objc(self):
        # 负对照：扫描器真能认出两种写法，且只放行名单里的文件
        sample = {
            "launchers/macos/Tests/X/A.swift": "let r = v.bitmapImageRepForCachingDisplay(in: v.bounds)\n",
            "macos/tests/b.m": "x;\nNSBitmapImageRep *r = [v bitmapImageRepForCachingDisplayInRect:v.bounds];\n",
            "skills/x/SKILL.md": "bitmapImageRepForCachingDisplay\n",
            "macos/tests/offscreen_render.h": "bitmapImageRepForCachingDisplay\n",
        }
        self.assertEqual(offenders(sample), ["launchers/macos/Tests/X/A.swift:1", "macos/tests/b.m:2"])


if __name__ == "__main__":
    unittest.main()
