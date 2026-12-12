# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""整单进度 overall（pack/jobs/overall.py）用两份真实出包事件流回放（脱敏，只留类型 / 时刻 / 里程碑 / 状态 / plan 权重）：
维护者 11-11「91% 又跳回 40%」「91% 到 99% 又跳回来」。期望值按事件手算，写成算式，不调实现"""
import json
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import overall  # noqa: E402


def replay(name, counts=False):
    o, seq = overall.Overall(), []
    for line in (HERE / "fixtures" / name).read_text(encoding="utf-8").splitlines():
        e = json.loads(line)
        if e["type"] == "plan":
            o.plan(e["milestones"])
        v = o.feed(e["type"], e["elapsed"], e["milestone"], e["state"], **(dict(done=e["done"], total=e["total"], sub=True) if counts else {}))
        seq.append((e, v))
    return seq


class Replay(unittest.TestCase):
    def test_windows_run_never_goes_back_and_failure_stays_below_100(self):
        # Windows 实机 v0.3.0 候选出 iPhone 包：编译着色器库里 5 套计数器先后出现，写单一 IMG 时失败
        seq = replay("progress_win_ipa_failed_img.jsonl")
        values = [v for _, v in seq if v is not None]
        self.assertTrue(values)
        self.assertEqual(values, sorted(values), "整条进度只增不减")
        self.assertLess(values[-1], 1.0, "失败的作业到不了 100%")
        total = 2.5 + 94.8 + 121.7 + 19.6
        first_direct = next(v for e, v in seq if e["milestone"] == "direct")
        self.assertAlmostEqual(first_direct, round((2.5 + 94.8) / total, 4), "进编译着色器库那一刻 = 前两步权重和 ÷ 总和")
        last_direct = [(e, v) for e, v in seq if e["milestone"] == "direct"][-1]
        t0 = next(e["elapsed"] for e, _ in seq if e["milestone"] == "direct")
        inside = min(0.95, (last_direct[0]["elapsed"] - t0) / 121.7)
        self.assertAlmostEqual(last_direct[1], round((2.5 + 94.8 + 121.7 * inside) / total, 4))
        self.assertLessEqual(max(values), 0.99)

    def test_mac_run_without_history_moves_by_steps_and_ends_at_100(self):
        # 全新数据目录：plan 各步都没有历史（expected None）→ 5 步等权、步内不按时间推；成功结果才 100%
        seq = replay("progress_mac_ipa_ok.jsonl")
        values = [v for _, v in seq if v is not None]
        self.assertEqual(values, sorted(values))
        firsts = {}
        for e, v in seq:
            if e["milestone"] and e["milestone"] not in firsts:
                firsts[e["milestone"]] = v
        self.assertEqual(firsts, {"unpack": 0.0, "refresh": 0.2, "analyze": 0.4, "direct": 0.6, "ipa": 0.8})
        self.assertEqual(seq[-1][0]["type"], "result")
        self.assertEqual(seq[-1][1], 1.0)
        self.assertEqual([v for e, v in seq if e["type"] != "result"][-1], 0.8, "收尾几个 1/1 的阶段（清理、写 IMG、组装 ipa）不回退也不提前到 100")

    def test_old_frontend_formula_did_go_back(self):
        # 负对照：原来前端按「本步当前计数器 done/total」填当前一步，同一份 Windows 事件流会回退（证明回放能抓住这个 bug）
        seq = replay("progress_win_ipa_failed_img.jsonl")
        w = {"unpack": 2.5, "refresh": 94.8, "direct": 121.7, "ipa": 19.6}
        order = list(w); total = sum(w.values()); old = []
        for e, _ in seq:
            m = e["milestone"]
            if m not in w:
                continue
            fill = min(1, e["done"] / e["total"]) if e["type"] == "progress" and e["total"] else 0
            old.append((sum(w[x] for x in order[:order.index(m)]) + w[m] * fill) / total)
        self.assertTrue(any(b < a for a, b in zip(old, old[1:])), "旧算法在这份事件流上确有回退")

    def test_jobs_without_plan_move_by_steps(self):
        # 装到手机 / 更新手机上的 S2Arm 等没有 plan 的作业：按「第几步 / 共几步」+ 本步计数推，只增不减，成功才 1。期望手算
        o = overall.Overall()
        self.assertEqual(o.feed("stage", 0.1, None, "running", 1, 6), 0.0)
        self.assertEqual(o.feed("stage", 2.0, None, "running", 2, 6), round(1 / 6, 4))
        self.assertEqual(o.feed("progress", 9.0, None, "running", 5, 6, 50, 100), round((4 + 0.5) / 6, 4))
        self.assertEqual(o.feed("stage", 9.5, None, "running", 1, 1), round((4 + 0.5) / 6, 4), "收尾的 1/1 阶段不让进度回退")
        self.assertEqual(o.feed("result", 10.0, None, "succeeded"), 1.0)
        f = overall.Overall()
        f.feed("stage", 0.1, None, "running", 2, 4)
        self.assertEqual(f.feed("result", 1.0, None, "failed"), 0.25, "失败停在原处")

    def test_tool_sub_counters_do_not_finish_the_step(self):
        # 11-21「更新这款」：共 2 步，第 1 步里重编着色器库。阶段工具的子计数先有一个 1/1 报满，之后编批库 3214 / 8191 MB 跑几小时。
        #   原先子计数也算本步计数：1/1 一来就 (0 + 1) / 2 = 50%，之后一直 50%。子计数不参与插值：只按作业自己的步计数（重编 7 段里第 2 段 = 2/7）推
        o = overall.Overall()
        self.assertEqual(o.feed("stage", 0.1, None, "running", 1, 2), 0.0)
        self.assertEqual(o.feed("progress", 1.0, None, "running", 1, 2, 2, 7), round((0 + 2 / 7) / 2, 4))
        self.assertEqual(o.feed("progress", 2.0, None, "running", 1, 2, 1, 1, sub=True), round((0 + 2 / 7) / 2, 4), "子计数报满不把本步算完")
        self.assertEqual(o.feed("progress", 3.0, None, "running", 1, 2, 3214, 8191, sub=True), round((0 + 2 / 7) / 2, 4))
        self.assertEqual(o.feed("progress", 4.0, None, "running", 1, 2, 3, 7), round((0 + 3 / 7) / 2, 4))
        self.assertEqual(o.feed("stage", 5.0, None, "running", 2, 2), 0.5)

    def test_update_without_own_counter_moves_by_long_sub_counters(self):
        # 12-09 #2875 Windows「更新这款」：共 2 步，第 1 步作业自己不报计数，只有阶段工具的子计数（直连库·翻译与收尾 n / 9069）。
        #   原先子计数一概不认，第 1 步几小时 overall 恒 0。期望手算：本步没有自己的计数 → 按总数 ≥ 20 的子计数推（最多 0.95）；
        #   短子计数 1/1 不算；两个长子计数同时在走取平均；换到第 2 步按步数从 0.5 起；成功才 1
        o = overall.Overall()
        self.assertEqual(o.feed("stage", 0.1, None, "running", 1, 2), 0.0)
        self.assertEqual(o.feed("progress", 1.0, None, "running", 1, 2, 1, 1, sub=True), 0.0, "短子计数 1/1 不把本步算完")
        self.assertEqual(o.feed("progress", 2.0, None, "running", 1, 2, 4534, 9069, sub=True), round((0 + 4534 / 9069) / 2, 4))
        self.assertEqual(o.feed("progress", 3.0, None, "running", 1, 2, 9064, 9069, sub=True), round((0 + 0.95) / 2, 4), "本步子计数最多算到 0.95")
        p = overall.Overall()
        p.feed("stage", 0.1, None, "running", 1, 2)
        self.assertEqual(p.feed("progress", 1.0, None, "running", 1, 2, 30, 100, sub=True, updates=[("直连抽取", 30, 100), ("S2Arm 抽取", 10, 100), ("拉取", 1, 1)]),
                         round((0 + (0.3 + 0.1) / 2) / 2, 4), "两个长子计数取平均，短计数不进")
        self.assertEqual(o.feed("stage", 4.0, None, "running", 2, 2), 0.5)
        self.assertEqual(o.feed("result", 5.0, None, "succeeded"), 1.0)

    # ---- 12-05：没有历史（untimed）时，本步内按本步自己的进度条推（本机第一次出某种包，解包 79 秒整体一直 0%）。期望按事件手算 ----
    UNTIMED = [{"id": i, "expected": None, "source": "none", "samples": 0} for i in ("unpack", "refresh", "direct", "ipa")]   # 4 步等权

    def untimed(self):
        o = overall.Overall()
        o.plan(self.UNTIMED)
        return o

    def test_untimed_step_moves_by_its_own_counter_and_caps(self):
        o = self.untimed()
        self.assertEqual(o.feed("stage", 0.1, "unpack", "running"), 0.0)
        self.assertEqual(o.feed("progress", 1.0, "unpack", "running", done=0, total=3855, sub=True), 0.0)
        self.assertEqual(o.feed("progress", 2.0, "unpack", "running", done=1927.5, total=3855, sub=True), round((0 + 0.5) / 4, 4), "解包到一半：(0 + 50%) / 4")
        self.assertEqual(o.feed("progress", 3.0, "unpack", "running", done=3855, total=3855, sub=True), round((0 + 0.95) / 4, 4), "本步计数满了也只到 STEP_CAP")
        self.assertEqual(o.feed("stage", 4.0, "refresh", "running"), 0.25, "换步：前一步整算，本步从 0 起")
        self.assertEqual(o.feed("progress", 5.0, "refresh", "running", done=50, total=200, sub=True), round((1 + 0.25) / 4, 4))
        self.assertEqual(o.feed("progress", 6.0, "refresh", "running", done=100, total=200), round((1 + 0.5) / 4, 4), "作业自己的字节计数（非子计数）照认")
        self.assertEqual(o.feed("result", 7.0, "refresh", "failed"), round((1 + 0.5) / 4, 4), "失败停在原处")

    def test_mac_run_without_history_with_counts(self):
        # 同一份全新数据目录的真实事件流，这回带上每条事件的 done / total：步内跟着本步计数走，不回退，成功才 100%
        seq = replay("progress_mac_ipa_ok.jsonl", counts=True)
        values = [v for _, v in seq if v is not None]
        self.assertEqual(values, sorted(values), "整条进度只增不减")
        at = lambda m, d, t: next(v for e, v in seq if e["milestone"] == m and e["done"] == d and e["total"] == t)
        self.assertEqual(at("analyze", 92, 92), round((2 + 0.95) / 5, 4), "分析步 92/92：(2 + STEP_CAP) / 5")
        self.assertEqual(at("direct", 1588, 3974), round((3 + 1588 / 3974) / 5, 4))
        self.assertEqual(at("direct", 35, 100), round((3 + 0.95) / 5, 4), "前一个计数器满了、后一个才开始：停在高位不回退（取舍，见文件头）")
        self.assertEqual(at("direct", 2, 5), 0.6, "小计数 2/5 不算")
        self.assertEqual(seq[-1][1], 1.0)

    def test_untimed_two_counters_in_one_step_never_go_back(self):
        # 同一步里计数器 A 跑满、B 从 0 开始：本步取本步内最大值，整体不回退
        o = self.untimed()
        o.feed("stage", 0.1, "direct", "running")
        self.assertEqual(o.feed("progress", 1.0, "direct", "running", done=3974, total=3974, sub=True), round((2 + 0.95) / 4, 4))
        self.assertEqual(o.feed("progress", 2.0, "direct", "running", done=0, total=100, sub=True), round((2 + 0.95) / 4, 4), "B 从 0 开始不拉回")
        self.assertEqual(o.feed("progress", 3.0, "direct", "running", done=60, total=100, sub=True), round((2 + 0.95) / 4, 4))
        self.assertEqual(o.feed("stage", 4.0, "ipa", "running"), 0.75)
        self.assertEqual(o.feed("progress", 5.0, "ipa", "running", done=10, total=40, sub=True), round((3 + 0.25) / 4, 4), "换步后本步从 0 重算（不沿用上一步的 95%）")
        self.assertEqual(o.feed("result", 6.0, "ipa", "succeeded"), 1.0)

    def test_untimed_small_counters_do_not_fill_the_step(self):
        # 1/1、k/10、6/5 这类小计数（总数 < 20）不算本步完成度；之后的大计数照常推
        o = self.untimed()
        o.feed("stage", 0.1, "ipa", "running")
        self.assertEqual(o.feed("progress", 1.0, "ipa", "running", done=1, total=1, sub=True), 0.75, "1/1 报满不把整步算完")
        self.assertEqual(o.feed("progress", 2.0, "ipa", "running", done=6, total=5, sub=True), 0.75, "出包 6/5 越界也不算")
        self.assertEqual(o.feed("progress", 3.0, "ipa", "running", done=19, total=19), 0.75, "总数 19 不认")
        self.assertEqual(o.feed("progress", 4.0, "ipa", "running", done=5, total=20, sub=True), round((3 + 0.25) / 4, 4), "总数 20 认")

    def test_untimed_parallel_counters_average(self):
        # 12-05 Windows 安卓直连步：直连抽取 5961 项与 S2Arm 抽取 5963 项并行，前者先满。原先整体跟着先满的那个到 95% 停住（还剩十几秒）；
        #   现在 = 本步出现过的各计数完成比例的平均（跑完的按满记）。期望手算，4 步等权，直连是第 3 步（前面 2 步）
        o = self.untimed()
        self.assertEqual(o.feed("stage", 0.1, "direct", "running"), 0.5)
        a1 = round((2 + 1297 / 5961) / 4, 4)
        self.assertEqual(o.feed("progress", 1.0, "direct", "running", done=1297, total=5961, sub=True, updates=[("A", 1297, 5961)]), a1)
        self.assertEqual(o.feed("progress", 2.0, "direct", "running", done=0, total=5963, sub=True, updates=[("B", 0, 5963)]), a1,
                         "B 刚出现：平均 (1297/5961 + 0) / 2 变小，整体不回退")
        self.assertEqual(o.feed("progress", 3.0, "direct", "running", done=3947, total=5963, sub=True, updates=[("A", 5961, 5961), ("B", 3947, 5963)]),
                         round((2 + (1 + 3947 / 5963) / 2) / 4, 4), "A 满、B 66%：本步按 (1 + 3947/5963) / 2，不是 A 一满就到 95%")
        self.assertEqual(o.feed("progress", 4.0, "direct", "running", done=5000, total=5963, sub=True, updates=[("B", 5000, 5963)]),
                         round((2 + (1 + 5000 / 5963) / 2) / 4, 4), "A 跑完不再出现，按满记")
        self.assertEqual(o.feed("progress", 5.0, "direct", "running", done=5963, total=5963, sub=True, updates=[("B", 5963, 5963)]),
                         round((2 + 0.95) / 4, 4), "都满：封 STEP_CAP")

    def test_untimed_step_own_sequence_counter(self):
        # 编排层按本步各子阶段报的「已做完几段 / 共几段」，名字同本步标签（准备资源，共 7 段）：总数不足 20 也认；别的小计数照旧不认。期望手算
        o = overall.Overall()
        o.plan([dict(m, label=l) for m, l in zip(self.UNTIMED, ("解包", "准备资源", "编译着色器库", "打安卓包"))])
        o.feed("stage", 0.1, "refresh", "running")
        self.assertEqual(o.feed("progress", 1.0, "refresh", "running", done=1, total=6, sub=True, updates=[("播种", 1, 6)]), 0.25, "播种 1/6 不认")
        self.assertEqual(o.feed("progress", 2.0, "refresh", "running", done=1, total=7, sub=True, updates=[("准备资源", 1, 7)]), round((1 + 1 / 7) / 4, 4))
        self.assertEqual(o.feed("progress", 3.0, "refresh", "running", done=6, total=7, sub=True, updates=[("准备资源", 6, 7), ("播种", 6, 6)]), round((1 + 6 / 7) / 4, 4))
        o.feed("stage", 4.0, "direct", "running")
        self.assertEqual(o.feed("progress", 5.0, "direct", "running", done=3, total=7, sub=True, updates=[("准备资源", 3, 7)]), 0.5, "别的步里同名小计数不认（标签是编译着色器库）")

    def test_timed_ignores_counters(self):
        # 有历史：仍按已用时 ÷ expected，计数器满了也不影响（原行为）
        o = overall.Overall()
        o.plan([{"id": "a", "expected": 10.0, "source": "history", "samples": 2}, {"id": "b", "expected": 30.0, "source": "history", "samples": 2}])
        self.assertEqual(o.feed("stage", 1.0, "a", "running"), 0.0)
        self.assertEqual(o.feed("progress", 3.0, "a", "running", done=100, total=100, sub=True), round(10 * (2 / 10) / 40, 4), "a 走了 2 秒：10 × 0.2 / 40，与计数满无关")
        self.assertEqual(o.feed("progress", 50.0, "a", "running", done=1, total=100), round(10 * 0.95 / 40, 4), "超时封 STEP_CAP")

    def test_no_plan_no_overall(self):
        o = overall.Overall()
        self.assertIsNone(o.feed("progress", 1.0, None))
        self.assertIsNone(o.feed("result", 2.0, None, "succeeded"))


if __name__ == "__main__":
    unittest.main()
