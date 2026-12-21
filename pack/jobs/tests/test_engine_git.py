"""clone_tree 保留空目录（10-23 走查起因是快照 .git 的空 refs 目录；快照不再带 .git 后，RomFS 等目录里的空目录照样要原样拷）。"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import types
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from build import clone_tree  # noqa: E402

ENV = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@t",
           GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@t")


def git(d, *a):
    subprocess.run(["git", "-C", str(d), *a], check=True, env=ENV, capture_output=True)


class CloneKeepsEmptyDirs(unittest.TestCase):
    def test_clone_keeps_empty_dirs(self):
        t = Path(tempfile.mkdtemp())
        src = t / "src"; (src / "romfs" / "empty" / "nested").mkdir(parents=True); (src / "romfs" / "a.bin").write_bytes(b"x")
        dst = t / "dst"; dst.mkdir()
        clone_tree(types.SimpleNamespace(check=lambda: None, progress=lambda *a: None), src, dst)
        self.assertTrue((dst / "romfs" / "empty" / "nested").is_dir())
        self.assertEqual((dst / "romfs" / "a.bin").read_bytes(), b"x")


class SnapshotIgnoresBuildOutputs(unittest.TestCase):
    """11-02 beta.3 走查：快照没带根 .gitignore，出包在副本里编出的 bin/ obj/ 被 pack/ipa.sh 的
    「git status --porcelain -- runtime ios graphics translator services compat Makefile」当成改动，玩家导出 iPhone 版死在最后一步。
    用真仓库的根 .gitignore 和 bundle_engine 的输入清单搭快照、造产物，期望那条检查看到的是空的；去掉 .gitignore 的反证要非空。"""
    ROOT = Path(__file__).resolve().parents[3]

    def snapshot(self, with_ignore):
        d = Path(tempfile.mkdtemp())
        (d / "graphics" / "widen").mkdir(parents=True); (d / "graphics" / "widen" / "a.cs").write_text("x\n")
        (d / "services" / "aot").mkdir(parents=True); (d / "services" / "aot" / "b.cs").write_text("y\n")
        if with_ignore:
            (d / ".gitignore").write_bytes((self.ROOT / ".gitignore").read_bytes())
        for a in (["init", "-q", "--template="], ["add", "--force", "--all"], ["commit", "-qm", "s"]):
            git(d, *a)
        for out in ("graphics/widen/bin/Release/x.dll", "graphics/widen/obj/project.assets.json", "services/aot/bin/y", "services/aot/obj/z"):
            (d / out).parent.mkdir(parents=True, exist_ok=True); (d / out).write_text("o\n")
        return subprocess.run(["git", "-C", str(d), "status", "--porcelain", "--", "runtime", "ios", "graphics", "translator", "services", "compat", "Makefile"],
                              env=ENV, capture_output=True, text=True, check=True).stdout

    def test_root_gitignore_is_an_engine_input(self):
        sys.path.insert(0, str(self.ROOT))
        from launchers.macos.bundle_engine import INPUTS
        self.assertIn(".gitignore", INPUTS)

    def test_root_build_props_is_an_engine_input(self):
        # 读取器身份（pack/orch/oneclick_win.py nx_unpack_id）算进仓根 Directory.Build.props：快照漏了它，玩家机现算的身份对不上预编件、出包找不到读取器
        sys.path.insert(0, str(self.ROOT))
        from launchers.macos.bundle_engine import snapshot_files
        self.assertIn("Directory.Build.props", {str(p) for p in snapshot_files(self.ROOT)})

    def test_build_outputs_do_not_count_as_changes(self):
        self.assertEqual(self.snapshot(True), "")
        self.assertIn("?? graphics/widen/bin/", self.snapshot(False))   # 反证：没有忽略规则就是旧的红


class RemovedPathsFromReleaseTags(unittest.TestCase):
    """D-4688：engine.json 的「已移除路径」表按 git 历史算（bundle_engine.removed_paths）。临时仓库造各版 tag，期望手写：
    v0.6.0 起各正式版发过、本版不发的源码文件列出来，带每一版发出时的 sha256（同一路径两版内容不同就两个哈希）；
    v0.6.0 之前就删掉的、测试树里的、不像正式版号的 tag 都不列；本版还在发的不列"""
    ROOT = Path(__file__).resolve().parents[3]

    def test_lists_files_old_releases_shipped_with_each_shipped_hash(self):
        import hashlib
        sys.path.insert(0, str(self.ROOT))
        from launchers.macos.bundle_engine import removed_paths
        d = Path(tempfile.mkdtemp())
        def put(rel, text):
            (d / rel).parent.mkdir(parents=True, exist_ok=True); (d / rel).write_text(text)
        def commit(tag=None):
            git(d, "add", "-A"); git(d, "commit", "-qm", tag or "c")
            if tag: git(d, "tag", tag)
        git(d, "init", "-q", "--template=")
        put("graphics/a.cs", "a"); put("graphics/old59.cs", "59"); commit("v0.5.9")
        (d / "graphics/old59.cs").unlink(); put("graphics/dsh/Pull.cs", "o1"); put("graphics/x/tests/gone.cs", "t"); put("docs/n.md", "n"); commit("v0.6.0")
        put("graphics/dsh/Pull.cs", "o2"); put("graphics/rc.cs", "rc"); commit("v0.6.1-rc")
        (d / "graphics/rc.cs").unlink(); commit("v0.6.1")
        for rel in ("graphics/dsh/Pull.cs", "graphics/x/tests/gone.cs", "docs/n.md"):
            (d / rel).unlink()
        put("graphics/dsh/pull/Pull.cs", "o2"); commit()
        sha = lambda t: hashlib.sha256(t.encode()).hexdigest()
        got = removed_paths(d, {"graphics\\a.cs": [1, "0"], "graphics\\dsh\\pull\\Pull.cs": [1, "0"]})
        self.assertEqual(got, {"graphics/dsh/Pull.cs": sorted([sha("o1"), sha("o2")])})
        self.assertEqual(removed_paths(d, {"graphics/a.cs": [1, "0"], "graphics/dsh/Pull.cs": [1, "0"]}), {})   # 本版还在发：不列


class ReaderValuesPassesPython(unittest.TestCase):
    """PATH 上没有 python3 且未设 S2A_PYTHON 时（Windows 常见），bundle_engine.reader_values / snapshot_fields
    调 bash 读 engine.json 必须把当前 Python 解释器（sys.executable）透传为 S2A_PYTHON；已有显式 S2A_PYTHON 时保留原值。"""
    ROOT = Path(__file__).resolve().parents[3]

    def test_reads_engine_json_without_python3_on_path(self):
        sys.path.insert(0, str(self.ROOT))
        from launchers.macos import bundle_engine

        commit = "0123456789abcdef0123456789abcdef01234567"
        scan_tree = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        romfs_oids = ["1111111111111111111111111111111111111111"]
        stage_keys = {st: f"key_{st}_0123456"[:16] for st in bundle_engine.SNAP_STAGES}

        with tempfile.TemporaryDirectory() as td:
            t = Path(td)
            snap = t / "snap"
            (snap / "pack/jobs").mkdir(parents=True)
            (snap / "graphics/nvn/tools").mkdir(parents=True)
            (snap / "tools").mkdir(parents=True)
            shutil.copy2(self.ROOT / "pack/stage_keyfiles.sh", snap / "pack/stage_keyfiles.sh")
            shutil.copy2(self.ROOT / "pack/roots.sh", snap / "pack/roots.sh")
            shutil.copytree(self.ROOT / "pack/orch", snap / "pack/orch")
            shutil.copy2(self.ROOT / "pack/share_std.py", snap / "pack/share_std.py")   # pack/orch/roots.py 认共用 RomFS 镜像软链用它（12-21）
            shutil.copy2(self.ROOT / "pack/jobs/filelock.py", snap / "pack/jobs/filelock.py")
            shutil.copy2(self.ROOT / "graphics/nvn/tools/romfs_list.py", snap / "graphics/nvn/tools/romfs_list.py")
            shutil.copy2(self.ROOT / "tools/stage_deps.py", snap / "tools/stage_deps.py")
            shutil.copy2(self.ROOT / "tools/pool_workers.py", snap / "tools/pool_workers.py")
            (snap / "engine.json").write_text(json.dumps({
                "commit": commit,
                "scanTree": scan_tree,
                "romfsIndexOids": romfs_oids,
                "stageFilesKeys": stage_keys,
                "listed": ["engine.json", "pack/stage_keyfiles.sh"],
            }), encoding="utf-8")

            fake_bin = t / "bin"
            fake_bin.mkdir()
            for tool in ("bash", "git", "dirname", "awk", "grep", "cut", "shasum", "cat", "tr", "sed", "pwd"):
                p = shutil.which(tool)
                if p:
                    (fake_bin / tool).symlink_to(p)

            clean_env = {k: v for k, v in os.environ.items() if k not in ("S2A_PYTHON", "S2A_PY")}
            clean_env["PATH"] = str(fake_bin)
            with patch.dict(os.environ, clean_env, clear=True):
                vals = bundle_engine.reader_values(snap)

        self.assertEqual(vals["sh_commit9"], [0, commit[:9] + "\n"])
        self.assertEqual(vals["sh_scan"], [0, scan_tree + "\n"])
        self.assertEqual(vals["sh_romfs"], [0, "\n".join(romfs_oids) + "\n"])
        self.assertEqual(vals["sh_root_src"], [0, commit + "\n"])
        for st, key in stage_keys.items():
            self.assertEqual(vals[f"sh_key_{st}"], [0, key + "\n"])

    def test_preserves_explicit_s2a_python_and_fills_when_missing(self):
        sys.path.insert(0, str(self.ROOT))
        from launchers.macos import bundle_engine

        with patch.dict(os.environ, {}, clear=True):
            self.assertEqual(bundle_engine._bash_env()["S2A_PYTHON"], sys.executable)
        with patch.dict(os.environ, {"S2A_PYTHON": ""}, clear=True):
            self.assertEqual(bundle_engine._bash_env()["S2A_PYTHON"], sys.executable)
        with patch.dict(os.environ, {"S2A_PYTHON": "/custom/python"}, clear=True):
            self.assertEqual(bundle_engine._bash_env()["S2A_PYTHON"], "/custom/python")


