# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from launchers.windows import bundle_runtime_win as bundle  # noqa: E402


class SmokeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.runtime = Path(cls.enterClassContext(tempfile.TemporaryDirectory()))
        cls.zstd = cls.runtime / "zstd/zstd.exe"
        cls.zstd.parent.mkdir()
        if os.name == "nt":
            subprocess.run(
                ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", """
                    $ErrorActionPreference = 'Stop'
                    Add-Type -OutputAssembly $env:S2A_TEST_ZSTD -OutputType ConsoleApplication -TypeDefinition @'
                    using System;
                    public static class ZstdStub {
                        public static int Main() {
                            Console.WriteLine("Zstandard CLI v1.5.7");
                            return int.Parse(Environment.GetEnvironmentVariable("S2A_TEST_ZSTD_EXIT"));
                        }
                    }
'@
                """],
                env=dict(os.environ, S2A_TEST_ZSTD=str(cls.zstd)),
                check=True,
            )
        else:
            cls.zstd.write_text('#!/bin/sh\necho "Zstandard CLI v1.5.7"\nexit "$S2A_TEST_ZSTD_EXIT"\n', encoding="utf-8")
            cls.zstd.chmod(0o755)

    def smoke(self, exit_code):
        run = subprocess.run

        def run_probe(cmd, **kwargs):
            if cmd[0] == str(self.zstd):
                self.assertEqual(cmd[1:], ["--version"])
                return run(cmd, **kwargs)
            return subprocess.CompletedProcess(cmd, 0, "python ok\nbash a\nvcrt ok\npathok\n", "")

        with patch.dict(os.environ, S2A_TEST_ZSTD_EXIT=str(exit_code)), patch.object(bundle.subprocess, "run", side_effect=run_probe):
            bundle.smoke(self.runtime)

    def test_zstd_nonzero_exit_rejects_valid_version(self):
        with self.assertRaisesRegex(SystemExit, r"zstd\.exe.*退出码 7.*v1\.5\.7"):
            self.smoke(7)

    def test_zstd_zero_exit_accepts_valid_version(self):
        self.smoke(0)

    def test_any_probe_nonzero_exit_rejects(self):
        # 维护者补：不只 zstd——任一探针（这里是 bash 管道）输出带预期标记、但非零退出，冒烟同样判红并报出退出码
        run = subprocess.run

        def run_probe(cmd, **kwargs):
            if cmd[0] == str(self.zstd):
                return run(cmd, **kwargs)
            rc = 3 if cmd[0].endswith("bash.exe") else 0
            return subprocess.CompletedProcess(cmd, rc, "python ok\nbash a\nvcrt ok\npathok\n", "")

        with patch.dict(os.environ, S2A_TEST_ZSTD_EXIT="0"), patch.object(bundle.subprocess, "run", side_effect=run_probe):
            with self.assertRaisesRegex(SystemExit, r"bash\.exe.*退出码 3"):
                bundle.smoke(self.runtime)


class ModulePathsTest(unittest.TestCase):
    """#2883 D-NDWM：._pth 下解释器不读 PYTHONPATH，引擎挂在 PYTHONPATH 上的启动钩子（依赖记账、长路径 winlong）在随包 Python 子进程里没加载。
    生成的 .pth 要把 PYTHONPATH 里位于引擎目录下的条目按原顺序插到脚本目录之后、引擎根之前，引擎外的不认（D-JSCG）。
    期望按规则手写：-E -S 起解释器（不读环境、不跑 site，模拟 ._pth 隔离），再 site.addsitedir 执行生成的 .pth、import sitecustomize。
    反证：module_paths 换回只插引擎根和脚本目录的旧 .pth 时，钩子目录不在 sys.path、执行到的不是钩子的 sitecustomize（本用例红）"""

    def test_engine_hooks_from_pythonpath(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t).resolve(); py = t / "python"; py.mkdir(); (py / "python312.zip").write_bytes(b"")
            site = bundle.module_paths(py)
            self.assertEqual((py / "python312._pth").read_text(encoding="ascii"), "python312.zip\n.\nLib\\site-packages\nimport site\n")
            eng, other = t / "Engine", t / "Other"
            hook, orch = eng / "tools/stage_deps_hook", eng / "pack/orch/site"
            for d, mark in ((hook, "hook"), (orch, "orch"), (other, "other")):
                d.mkdir(parents=True); (d / "sitecustomize.py").write_text(f"import sys; sys._s2a_site = {mark!r}\n", encoding="utf-8")
            code = ("import site, sys; site.addsitedir(sys.argv[1])\ntry: import sitecustomize\nexcept ImportError: pass\n"
                    "print(repr([sys.path[:4], getattr(sys, '_s2a_site', None)]))")
            env = dict(os.environ, S2A_ENGINE=str(eng), PYTHONPATH=os.pathsep.join(map(str, (hook, other, orch))))
            out = subprocess.run([sys.executable, "-E", "-S", "-c", code, str(site)], env=env, capture_output=True, text=True, check=True).stdout
            path, mark = eval(out)
            self.assertEqual(path, ["", str(hook), str(orch), str(eng)])   # -c → ''；引擎内两条按 PYTHONPATH 原顺序；Other 不在
            self.assertNotIn(str(other), out)
            self.assertEqual(mark, "hook")   # 依赖记账钩子排最前（它再接续 pack/orch/site）
            env.pop("S2A_ENGINE")   # 没设引擎目录：PYTHONPATH 一条都不认
            out = subprocess.run([sys.executable, "-E", "-S", "-c", code, str(site)], env=env, capture_output=True, text=True, check=True).stdout
            self.assertEqual(eval(out)[0][:1], [""]); self.assertNotIn(str(hook), out); self.assertNotIn(str(orch), out)


if __name__ == "__main__":
    unittest.main()
