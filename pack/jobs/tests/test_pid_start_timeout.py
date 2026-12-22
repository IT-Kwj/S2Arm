"""取消前核进程身份（防进程号被系统复用后误杀别人的进程）。期望按规则手写：
- pid_start（ps 读启动时刻）：机器满载 ps 没回 → 按给的时限重试；都没回 / 不许 exec → 空串，不抛异常；读到了原样返回。
- pid_birth（内核启动时刻，不起子进程）：Linux /proc/<pid>/stat、macOS libproc；同一进程两次读相同，macOS 读数与 ps 的启动秒对得上。
- process_identity：先比内核启动时刻，再比 ps 启动时刻（带重试），都判不出 → 'unknown'。
- cancel 会发信号：'same' 才杀；'other' 拒（job_pid_reused）；'unknown' 也不杀，报「无法确认」（job_pid_unverified），任务按自己的时限收尾。
  读不到正是机器最忙、进程号最容易被复用的时候（上一版「读不到按同一进程」在这时会去杀）。
  负对照：改前的 cancel 在「进程号被复用 + 启动时刻读不到」时照样发 TERM（test_reused_and_unreadable_no_signal 在改前红）。
- 只读的判活（抢占等退出、S 级队列活着判定）：判不出当还活着（多等是安全的一边），对不上才算没了。"""
import json, os, signal, subprocess, sys, tempfile, time, unittest
from pathlib import Path
from unittest import mock
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import core

LSTART = ["/bin/ps", "-o", "lstart="]
OTHER = "Thu Jan  1 00:00:00 1970"


def ps_timeouts(n):
    """前 n 次「读启动时刻」的 ps 超时，其余照常（真跑 ps）；返回 (side_effect, 计数表)"""
    real, seen = subprocess.run, []

    def run(cmd, *a, **k):
        if list(cmd[:3]) == LSTART:
            seen.append(k.get("timeout"))
            if len(seen) <= n:
                raise subprocess.TimeoutExpired(cmd, k.get("timeout"))
        return real(cmd, *a, **k)
    return run, seen


@unittest.skipIf(os.name == "nt", "Windows 走 winproc")
class PidStart(unittest.TestCase):
    def test_timeout_degrades_to_empty(self):
        with mock.patch.object(core.subprocess, "run", side_effect=subprocess.TimeoutExpired(["/bin/ps"], 5)):
            self.assertEqual(core.pid_start(123), "")
            self.assertEqual(core.pid_start(123, timeouts=(5, 30)), "")

    def test_retry_with_longer_limit(self):
        run, seen = ps_timeouts(1)
        with mock.patch.object(core.subprocess, "run", side_effect=run):
            got = core.pid_start(os.getpid(), timeouts=(5, 30))
        self.assertEqual((seen, bool(got)), ([5, 30], True))

    def test_ok_passthrough(self):
        done = subprocess.CompletedProcess(["/bin/ps"], 0, stdout="Wed Dec  9 18:00:00 2026\n", stderr="")
        with mock.patch.object(core.subprocess, "run", return_value=done):
            self.assertEqual(core.pid_start(123), "Wed Dec  9 18:00:00 2026")


@unittest.skipUnless(sys.platform == "darwin" or sys.platform.startswith("linux"), "内核启动时刻只读 Linux / macOS")
class PidBirth(unittest.TestCase):
    def test_stable_and_distinct(self):
        child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
        self.addCleanup(lambda: (child.kill(), child.wait()))
        a, b = core.pid_birth(child.pid), core.pid_birth(child.pid)
        self.assertTrue(a and a == b, (a, b))
        self.assertNotEqual(a, core.pid_birth(os.getpid()))   # 本进程比子进程起得早
        self.assertEqual(core.pid_birth(2 ** 22 + 12345), "")   # 不存在的进程号

    @unittest.skipUnless(sys.platform == "darwin", "核 macOS proc_bsdinfo 偏移")
    def test_darwin_matches_ps_second(self):
        birth = core.pid_birth(os.getpid())
        ps = core.pid_start(os.getpid())
        self.assertEqual(int(birth.split(":")[1].split(".")[0]), int(time.mktime(time.strptime(ps, "%a %b %d %H:%M:%S %Y"))), (birth, ps))


@unittest.skipIf(os.name == "nt", "Windows 走 winproc.cancel_verified")
class Cancel(unittest.TestCase):
    def _job(self, **record):
        """真起一个子进程当「在跑的任务」，按 core 的格式写它的作业记录（缺省 pidStart / pidBirth 取真值，可覆盖）→ (私有目录, 子进程)"""
        child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
        self.addCleanup(lambda: (child.poll() is None and child.kill(), child.wait()))
        private = Path(tempfile.mkdtemp()); self.addCleanup(lambda: __import__("shutil").rmtree(private, ignore_errors=True))
        path, _ = core.job_files(private, "t1")
        path.parent.mkdir(parents=True, exist_ok=True)
        rec = dict(schema=1, id="t1", operation="ipa", state="running", pid=child.pid,
                   pidStart=core.pid_start(child.pid), pidBirth=core.pid_birth(child.pid))
        rec.update(record)
        path.write_text(json.dumps(rec))
        return private, child

    def refused(self, private, child, code):
        with self.assertRaises(core.Failure) as e:
            core.cancel(private, "t1")
        self.assertEqual(e.exception.code, code)
        time.sleep(0.2)
        self.assertIsNone(child.poll())   # 没发信号，还活着

    def test_reused_and_unreadable_no_signal(self):
        """进程号被复用（记录的启动时刻是别人的）+ 这会儿两路启动时刻都读不到 → 不发信号、报无法确认"""
        private, child = self._job(pidStart=OTHER, pidBirth="x:1")
        run, _ = ps_timeouts(99)
        with mock.patch.object(core, "pid_birth", return_value=""), mock.patch.object(core.subprocess, "run", side_effect=run):
            self.refused(private, child, "job_pid_unverified")

    def test_old_record_ps_unreadable_no_signal(self):
        """老记录没有内核启动时刻、ps 两次都没回 → 不杀"""
        private, child = self._job(pidBirth=None)
        run, seen = ps_timeouts(99)
        with mock.patch.object(core.subprocess, "run", side_effect=run):
            self.refused(private, child, "job_pid_unverified")
        self.assertEqual(seen, [5, 30])

    @unittest.skipUnless(sys.platform == "darwin" or sys.platform.startswith("linux"), "内核启动时刻只读 Linux / macOS")
    def test_kernel_identity_cancels_under_load(self):
        """ps 一直没回（满载），内核启动时刻对得上 → 照样取消（12-21 launcher_client_test 那类偶发红不回来）"""
        private, child = self._job()
        run, _ = ps_timeouts(99)
        with mock.patch.object(core.subprocess, "run", side_effect=run):
            got = core.cancel(private, "t1")
        self.assertTrue(got.get("cancelled"), got)
        self.assertEqual(child.wait(timeout=10), -signal.SIGTERM)

    def test_ps_retry_then_same_cancels(self):
        """没有内核启动时刻：ps 第一次没回、第二次（更长时限）读到且对得上 → 取消"""
        private, child = self._job(pidBirth=None)
        run, seen = ps_timeouts(1)
        with mock.patch.object(core.subprocess, "run", side_effect=run):
            got = core.cancel(private, "t1")
        self.assertTrue(got.get("cancelled"), got)
        self.assertEqual((seen[:2], child.wait(timeout=10)), ([5, 30], -signal.SIGTERM))

    def test_different_process_refused(self):
        private, child = self._job(pidBirth="x:1")
        self.refused(private, child, "job_pid_reused")
        private, child = self._job(pidStart=OTHER, pidBirth=None)
        self.refused(private, child, "job_pid_reused")


@unittest.skipIf(os.name == "nt", "Windows 走 winproc")
class ReadOnlyLiveness(unittest.TestCase):
    REC = "Mon Dec 21 11:00:00 2026"

    def test_same_process_three_states(self):
        for ident, want in (("unknown", True), ("same", True), ("other", False)):
            with self.subTest(ident=ident), mock.patch.object(core, "process_identity", return_value=ident):
                self.assertIs(core.same_process(123, self.REC), want)
        self.assertIs(core.same_process(123, "", ""), True)   # 没记录：不比

    def test_queue_live(self):
        import sgrade
        q = dict(pid=os.getpid(), pidStart=self.REC)
        with mock.patch.object(core, "process_identity", return_value="unknown"):
            self.assertTrue(sgrade._queue_live(q))
        with mock.patch.object(core, "process_identity", return_value="other"):
            self.assertFalse(sgrade._queue_live(q))


if __name__ == "__main__":
    unittest.main()
