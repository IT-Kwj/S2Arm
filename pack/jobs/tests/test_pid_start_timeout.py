"""pid_start：机器满载时 /bin/ps 5 秒没回（12-09 门禁机满载，test_saves 建 Context 时 TimeoutExpired 整例 ERROR）。
期望手写：ps 超时 → 返回空串（与 ps 不许 exec 同一退化：辨陌生人检查跳过），不抛异常；ps 正常 → 原样返回它的输出。
same_process（12-21 Linux 门禁机偶发红：launcher_client_test 取消报「记录的进程号已不是这个任务」退 2）：判不出（空串）不算「换了人」——
  取消照样发信号、子进程被 TERM 掉；只有两边都读得到且不同才拒绝（负对照：改前 cancel 拿空串比记录值，ps 超时那例抛 job_pid_reused）。
  抢占等退出（core.preempt_background 的 left 过滤）与 S 级队列活着判定（sgrade._queue_live）同一判法：判不出当还活着。"""
import json, os, signal, subprocess, sys, tempfile, unittest
from pathlib import Path
from unittest import mock
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import core


class PidStartTimeout(unittest.TestCase):
    @unittest.skipIf(core.os.name == "nt", "Windows 走 winproc")
    def test_ps_timeout_degrades_to_empty(self):
        with mock.patch.object(core.subprocess, "run", side_effect=subprocess.TimeoutExpired(["/bin/ps"], 5)):
            self.assertEqual(core.pid_start(123), "")

    @unittest.skipIf(core.os.name == "nt", "Windows 走 winproc")
    def test_ps_ok_passthrough(self):
        done = subprocess.CompletedProcess(["/bin/ps"], 0, stdout="Wed Dec  9 18:00:00 2026\n", stderr="")
        with mock.patch.object(core.subprocess, "run", return_value=done):
            self.assertEqual(core.pid_start(123), "Wed Dec  9 18:00:00 2026")


@unittest.skipIf(os.name == "nt", "Windows 走 winproc.cancel_verified")
class SameProcess(unittest.TestCase):
    REC = "Mon Dec 21 11:00:00 2026"

    def test_three_states(self):
        for now, want in (("", True), (self.REC, True), ("Mon Dec 21 11:00:09 2026", False)):
            with self.subTest(now=now), mock.patch.object(core, "pid_start", return_value=now):
                self.assertIs(core.same_process(123, self.REC), want)
        with mock.patch.object(core, "pid_start", return_value="whatever"):
            self.assertIs(core.same_process(123, ""), True)   # 没记录：不比
            self.assertIs(core.same_process(123, None), True)

    def _job(self):
        """真起一个子进程当「在跑的任务」，按 core 的格式写它的作业记录（pidStart 取真值）→ (私有目录, 任务号, 子进程)"""
        child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
        self.addCleanup(lambda: (child.poll() is None and child.kill(), child.wait()))
        private = Path(tempfile.mkdtemp()); self.addCleanup(lambda: __import__("shutil").rmtree(private, ignore_errors=True))
        path, _ = core.job_files(private, "t1")
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(dict(schema=1, id="t1", operation="ipa", state="running", pid=child.pid, pidStart=core.pid_start(child.pid))))
        return private, child

    def test_cancel_when_ps_times_out(self):
        private, child = self._job()
        real = subprocess.run

        def slow_ps(cmd, *a, **k):   # 只让「读启动时间」的 ps 超时，其余照常
            if list(cmd[:3]) == ["/bin/ps", "-o", "lstart="]:
                raise subprocess.TimeoutExpired(cmd, 5)
            return real(cmd, *a, **k)
        with mock.patch.object(core.subprocess, "run", side_effect=slow_ps):
            got = core.cancel(private, "t1")
        self.assertTrue(got.get("cancelled"), got)
        self.assertEqual(child.wait(timeout=10), -signal.SIGTERM)

    def test_cancel_refuses_a_different_process(self):
        private, child = self._job()
        with mock.patch.object(core, "pid_start", return_value="Thu Jan  1 00:00:00 1970"):
            with self.assertRaises(core.Failure) as e:
                core.cancel(private, "t1")
        self.assertEqual(e.exception.code, "job_pid_reused")
        self.assertIsNone(child.poll())   # 没发信号，还活着

    def test_queue_live_when_unknown(self):
        import sgrade
        q = dict(pid=os.getpid(), pidStart=self.REC)
        with mock.patch.object(core, "pid_start", return_value=""):
            self.assertTrue(sgrade._queue_live(q))
        with mock.patch.object(core, "pid_start", return_value="Thu Jan  1 00:00:00 1970"):
            self.assertFalse(sgrade._queue_live(q))


if __name__ == "__main__":
    unittest.main()
