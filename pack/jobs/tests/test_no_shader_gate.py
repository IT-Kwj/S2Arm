# SPDX-License-Identifier: Apache-2.0
"""Linux 出 iPhone / iPad 包、离线着色器（Darling + Apple Metal Toolchain）没装好：要玩家明说「不带着色器库也出」才出（12-11）。
两种入口同一个闸（pack/orch/oneclick_win.py no_shader_gate）：
  ① 命令行直接跑一键出包：给 --without-shaders 才出，否则开头就停（不解包）；
  ② 启动器界面 / 控制口：确认页选「仍然出包」或控制口带 withoutShaders → 计划 withoutShaders → 子作业请求 withoutShaders →
     作业环境 S2A_NO_SHADER_LIB_OK=1 → 同一个闸放行；没带就同样开头报错，错误码 metal_unavailable（「去设置里装 Metal 编译组件」）。
Windows 缺 Metal 不经这里（启动器确认页告知、玩家自选，#3030），安卓包不编 Metal。期望按这份口径手写，不由被测实现推。"""
import json
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

from jobcase import JobCase, ROOT
from core import Failure
import errors
import export_plan

sys.path.insert(0, str(ROOT))
from pack.orch import oneclick_win as ow   # noqa: E402


class Run:
    def __init__(self):
        self.said = []

    def say(self, text):
        self.said.append(text)


class Gate(unittest.TestCase):
    def gate(self, allowed, target="ios", linux=True, win=False, ready=False):
        run = Run()
        with patch.object(ow, "LINUX", linux), patch.object(ow, "WIN", win), patch.object(ow, "_linux_metal_ready", return_value=ready):
            ow.no_shader_gate(run, target, allowed)
        return run.said

    def test_missing_not_allowed_stops_with_how_to_install(self):
        for target in ("ios", "mac"):
            with self.subTest(target=target), self.assertRaises(ow.Fail) as e:
                self.gate(False, target)
            msg = str(e.exception)
            for want in ("没装好离线着色器", "Darling + Apple Metal Toolchain", "设置 → 离线着色器", "--without-shaders", "withoutShaders"):
                self.assertIn(want, msg)

    def test_missing_allowed_goes_on_with_yellow(self):
        said = self.gate(True)
        self.assertEqual(len(said), 1)
        self.assertTrue(said[0].startswith("【黄】") and "不带着色器库" in said[0], said)

    def test_no_gate_when_ready_android_or_windows(self):
        self.assertEqual(self.gate(False, ready=True), [])   # 装好了：照常出，不问
        self.assertEqual(self.gate(False, target="android"), [])   # 安卓出 Vulkan 库，不编 Metal
        self.assertEqual(self.gate(False, linux=False, win=True), [])   # Windows：启动器确认页（#3030），作业层照旧
        self.assertEqual(self.gate(False, linux=False, win=False), [])   # Mac：xcrun 自带

    def test_cli_flag_and_env_reach_gate(self):
        # 命令行：--without-shaders；作业层起一键出包：S2A_NO_SHADER_LIB_OK=1。都没有 → 开头就停，解包一步都不走
        seen = []
        def gate(run, target, allowed):
            seen.append(allowed)
            raise ow.Fail("停")
        cases = ((["--without-shaders"], {}, True), ([], {"S2A_NO_SHADER_LIB_OK": "1"}, True), ([], {}, False))
        for argv, env, want in cases:
            with self.subTest(argv=argv, env=env), patch.object(ow, "no_shader_gate", gate), \
                    patch.object(ow, "unpack", side_effect=AssertionError("闸前不该解包")), \
                    patch.object(ow, "from_extract", side_effect=AssertionError("闸前不该读解包目录")), \
                    patch.dict(os.environ, env, clear=False), patch.object(ow, "work_temp"), patch.object(ow, "share_walk_dir"):
                if not env:
                    os.environ.pop("S2A_NO_SHADER_LIB_OK", None)
                out = Path(self.tmp) / f"o{len(seen)}"
                try:
                    ow.main(["x.nsp", "--out", str(out), *argv])
                except (SystemExit, ow.Fail):
                    pass
                self.assertEqual(seen[-1], want)

    def setUp(self):
        import tempfile
        self.tmp = tempfile.mkdtemp(prefix="nsg-")
        self.addCleanup(__import__("shutil").rmtree, self.tmp, True)

    def test_failure_classified_as_metal_unavailable(self):
        try:
            self.gate(False)
        except ow.Fail as e:
            log = "【红】" + str(e)
        code, _ = errors.classify_failure("direct", None, [log])
        self.assertEqual(code, "metal_unavailable")


class Plumbing(JobCase):
    def context(self, operation="ipa", **extra):
        self.sequence += 1
        from core import Context
        return Context(self.request | dict(taskId=f"nsg-{self.sequence}", operation=operation, gameId="0100000000010000") | extra)

    def test_request_contract(self):
        self.context("ipa", withoutShaders=True); self.context("build", withoutShaders=False)
        for op, value in (("catalog", True), ("ipa", "true"), ("android", True), ("build", 1)):
            with self.subTest(op=op, value=value), self.assertRaises(Failure):
                self.context(op, withoutShaders=value)

    def test_env_carries_choice(self):
        self.assertEqual(self.context("ipa", withoutShaders=True).env().get("S2A_NO_SHADER_LIB_OK"), "1")
        for c in (self.context("ipa"), self.context("ipa", withoutShaders=False)):
            self.assertNotIn("S2A_NO_SHADER_LIB_OK", c.env())
        with patch.dict(os.environ, {"S2A_NO_SHADER_LIB_OK": "1"}):   # 作业进程自己环境里的不往下传：只认这一单的请求
            self.assertNotIn("S2A_NO_SHADER_LIB_OK", self.context("ipa").env())

    def child_request(self, plan, platform):
        c = self.context("export", plan=plan)
        with patch.object(c, "run"), patch.object(export_plan, "_outcome", return_value={}):
            export_plan._run_step(c, "child-1", "0100000000010000", platform, plan, None, False)
        return json.loads((c.logs / "jobs" / "child-1.request.json").read_text(encoding="utf-8"))

    def test_plan_to_child_request(self):
        on = dict(source="inline", items=[], withoutShaders=True)
        for platform in ("iphone", "appletv", "mac"):
            with self.subTest(platform=platform):
                self.assertIs(self.child_request(on, platform).get("withoutShaders"), True)
        self.assertNotIn("withoutShaders", self.child_request(on, "android"))   # 安卓子作业不认这个字段（请求会被拒）
        self.assertNotIn("withoutShaders", self.child_request(dict(source="inline", items=[]), "iphone"))


if __name__ == "__main__":
    unittest.main()
