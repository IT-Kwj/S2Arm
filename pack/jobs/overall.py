# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""整单进度（每条作业事件的 overall，0–1）：作业层唯一一份，前端只显示它、不自己拼。

为什么在这里算（11-11 维护者：「编译着色器这一步百分比反复到 91% 又跳回 40%」「最后一步也是，91% 到 99% 又跳回来」）：
前端原先按「当前计数器的 done / total」填当前一步。一步里几个计数器先后出现（抽取 1..4/4 → 直连库 k/5 → 翻译与收尾 n/3974 → 编批库 0..100），
还有贯穿整单的「刷新各阶段 k/10」夹在中间、「出包 6/5」越界；收尾几个阶段（清理、写单一 IMG、组装 ipa）各报 1/1。
每换一个计数器，百分比就回退。

口径（期望值可以不跑实现、按事件手算）：
- 权重 = plan 事件里各里程碑的本机实测（source=history 且有样本的 expected；source=reuse 的按记录、缺了 0；pack/jobs/milestones.py），
  每步至少 1 秒；有任何一步没有实测 → 各步等权。
  与前端分段条的分段宽度同一口径（ExportSessionView / ExportPages.cs weights）。
- 当前里程碑内部的完成度：
  · 有历史（timed）：本步已用时 ÷ 本步 expected，最多 STEP_CAP。计数器不参与。
  · 没有历史（untimed，各步等权）：本步自己的进度条，即这条 progress 事件的 done / total（前端本步小进度条显示的就是它：
    Mac JobProgress.fraction、Windows MilestoneTrack.Fraction；阶段工具的事件里它是 core.stage_progress 选出的 main 计数），最多 STEP_CAP。
    12-05：本机第一次出某种包（各步都没有历史），原先本步内一律 0、只在换步时跳，解包 79 秒整体一直 0%、本步小进度条却在走，玩家以为卡死。
    两个旧坑正面处理：
    ① 同一步里几个计数器先后出现、互不嵌套（11-11「91% 又跳回 40%」）→ 按这条事件的计数算出的值可能比上一条小，但整体取历史最大（下面），
      所以不回退；步内封顶 STEP_CAP，本步没做完时不把整步算满。换步后按新一步的计数从 0 算（新一步的前面各步权重已整算进去）。
      不另记「本步内最大值」：本步的前段权重固定，算出值随步内完成度单调，整体取最大已等价。
    ② 小计数一报满就把整步算完（11-21「更新这款」一开头 1/1 → 50% 卡几小时）→ 只认总数 ≥ FINE_TOTAL（20）的计数：
      与 core.stage_progress 的逐项计数（counters）同一个门槛；收尾各段 1/1、「刷新各阶段 k/10」「出包 6/5」这类步序计数都进不来。
      counters 额外收的「直连库·」短计数（如拉取基础管线 12 项）这里也不认：短计数报满同样会把整步一下推到高位，与上面同理。
      作业自己发的字节计数（core.progress，unit B）总数天然 ≥ 20，照认。
    ③ 同一步里几个计数器同时在走（12-05 Windows 安卓直连步：直连抽取 5961 项与 S2Arm 抽取 5963 项并行，前者先满）：原先只看这条事件的主计数，
      整体跟着跑得快的那个到 95% 后停住，另一个还要走十几秒。本步完成度改为本步里出现过的各个够格计数完成比例的平均（按名字记，跑完的按满算），
      每条事件带上这一秒读到的全部计数（core.stage_progress 的 updates），不只主计数。新计数器刚出现时平均值会变小，整体取历史最大不回退，
      平均值追上来以后接着走。没有名字的计数（作业自己的字节计数 core.progress）按同一个计数器算，与原先一致。
    ④ 本步自己的步序计数：名字与本步标签（plan 的 label，如「准备资源」）相同的计数是编排层按本步各子阶段报的「已做完几段 / 共几段」，
      天然覆盖整步，总数不足 FINE_TOTAL 也认（②防的是只覆盖一小段的短计数）。各子阶段是黑盒、没有更细的真实计数时，本步靠它走。
    剩下的取舍：一步里前一个计数器跑满、后一个才从 0 开始（如直连步翻译与收尾满了、编批库才开编），平均值掉下去，整体停在高位直到后一个追上；
    不按「第几个计数器」拼，因为一步里有几个计数器事先不知道，拼出来的数照样会回退。
- overall = (前面各步权重和 + 本步权重 × 本步完成度) ÷ 权重总和，最多 RUN_CAP；只增不减（取历史最大）。
- 成功的结果事件（state succeeded / completed）才到 1。失败、取消停在原处。
- 没有 plan 的作业（装到手机、续签、删除、装回、更新手机上的 S2Arm…）：按「第几步 / 共几步」（core.begin 的 number / count）推，
  本步内按本步计数 done / total 插进去：(第几步 − 1 + 本步完成度) ÷ 共几步；同样只增不减、成功才到 1（11-11 维护者：更新页做完还写「正在更新」）。
  本步计数优先认作业自己发的计数（core.progress / emit("progress", done, total)）；本步没有它时才认阶段工具进度文件里的子计数（core.emit_stage_counter，带 counters），
  且只认总数 ≥ FINE_TOTAL 的、几个取平均、最多 STEP_CAP（12-09 #2875：Windows「更新这款」第 1 步只有子计数，原先一概不认、几小时恒 0）。不认短子计数的原因：
  子计数在一步里先后出现、互不嵌套，一个小计数报满（如某段 1/1）就会把本步算成做完——「更新这款」因此第一步一开头就到 50%，
  之后编批库 3214 / 8191 MB 走了几小时整单还是 50%（11-21）。子计数照常随事件发出，由前端单独显示（已完成 / 总数 / 速度）。
  plan 先到、或作业中途才到 plan：从那以后按 plan 算（按步算出的值只用在 plan 到之前，plan 一到从 0 重新按 plan 推）。
- 既没有 plan、也没有「共几步」：不给 overall（None），前端按原来的计数显示。
"""

STEP_CAP = 0.95
RUN_CAP = 0.99
FINE_TOTAL = 20   # untimed 步内只认总数不少于它的计数（同 core.stage_progress 逐项计数的门槛）


class Overall:
    def __init__(self):
        self.value = None
        self.weights = None      # [(里程碑 id, 权重)]
        self.timed = False       # 有没有历史（决定本步内部按时间推不推）
        self.current = None
        self.started = 0.0
        self.labels = {}         # 里程碑 id → 标签（④ 本步自己的步序计数按它认）
        self.counts = {}         # 本步里出现过的够格计数：名字 → 完成比例（③）

    def plan(self, milestones):
        def measured(m):   # 同前端 Milestone.measured（PackModels.cs / Milestones.swift）：复用的步按记录（缺了 0），有本机历史的取它，其余算没有
            e = m.get("expected")
            if m.get("source") == "reuse":
                return float(e or 0)
            return float(e) if m.get("source") == "history" and (m.get("samples") or 0) > 0 and isinstance(e, (int, float)) else None
        rows = [(m.get("id"), measured(m)) for m in milestones or [] if m.get("id")]
        self.labels = {m.get("id"): m.get("label") for m in milestones or [] if m.get("id") and m.get("label")}
        if not rows:
            return
        self.timed = all(e is not None for _, e in rows) and sum(e for _, e in rows) > 0
        self.weights = [(mid, max(float(e), 1.0) if self.timed else 1.0) for mid, e in rows]   # 每步至少按 1 秒（同前端分段条 weights）
        if self.value is None or getattr(self, "stepped", False):   # plan 到之前按步算的值作废，从 0 按 plan 推（出包的 plan 在第一条 1/1 阶段之后马上到，那时还是 0）
            self.value, self.stepped = 0.0, False

    def feed(self, kind, elapsed, milestone, state=None, step=None, steps=None, done=None, total=None, sub=False, updates=None):
        """一条事件 → 这条事件该带的 overall（None = 本作业没有整单进度）；sub = 阶段工具的子计数（只对没有 plan 的作业有意义：那里不参与按步插值；有 plan 的 untimed 步内照认，见文件头）；
        updates = 这条事件读到的各个计数 [(名字, 已完成, 总数)]（core.stage_progress 一次读到的全部行，各取最新），没给就按 done / total 算一个无名计数"""
        if self.weights is None:
            return self._by_steps(kind, state, step, steps, done, total, sub, updates)
        if kind == "result":
            if state in ("succeeded", "completed"):
                self.value = 1.0
            return round(self.value, 4)
        ids = [mid for mid, _ in self.weights]
        if milestone in ids:
            if milestone != self.current:
                self.current, self.started, self.counts = milestone, elapsed, {}
            k = ids.index(milestone)
            before = sum(w for _, w in self.weights[:k])
            w = self.weights[k][1]
            if self.timed:
                inside = min(STEP_CAP, max(0.0, elapsed - self.started) / w) if w > 0 else 0.0
            else:   # 本步各个够格计数的平均完成比例（③ ④）；还没有够格计数时算 0，整体取历史最大不回退
                rows = updates if updates is not None else [(None, done, total)] if kind == "progress" else []
                own = self.labels.get(milestone)
                for name, d, t in rows:
                    if isinstance(d, (int, float)) and isinstance(t, (int, float)) and t > 0 and (t >= FINE_TOTAL or (own and name == own)):
                        self.counts[name] = min(1.0, max(0.0, d / t))
                inside = min(STEP_CAP, sum(self.counts.values()) / len(self.counts)) if self.counts else 0.0
            total = sum(w for _, w in self.weights)
            raw = min(RUN_CAP, (before + w * inside) / total) if total > 0 else 0.0
            self.value = max(self.value, raw)
        return round(self.value, 4)

    def _by_steps(self, kind, state, step, steps, done, total, sub=False, updates=None):
        """没有 plan：(第几步 − 1 + 本步完成度) ÷ 共几步。本步完成度：作业自己报过本步计数（core.progress，覆盖整步）就按它；
        没报过时按阶段工具的子计数——只认总数 ≥ FINE_TOTAL 的（短计数 1/1 报满不把整步算完，11-21），几个同时在走按名字取平均，最多 STEP_CAP。
        12-09 #2875：Windows「更新这款」第 1 步只有子计数（直连库·翻译与收尾 9064/9069），原先子计数一概不认，整单 overall 几小时恒为 0"""
        if kind == "result":
            if self.value is None:
                return None
            if state in ("succeeded", "completed"):
                self.value = 1.0
            return round(self.value, 4)
        if not steps or not step:
            return None if self.value is None else round(self.value, 4)
        if step != getattr(self, "step_at", None):
            self.step_at, self.own, self.subs = step, None, {}
        if kind == "progress":
            rows = updates if sub and updates is not None else [(None, done, total)]
            for name, d, t in rows:
                if not (isinstance(d, (int, float)) and isinstance(t, (int, float)) and t > 0):
                    continue
                if not sub:
                    self.own = min(1.0, max(0.0, d / t))
                elif t >= FINE_TOTAL:
                    self.subs[name] = min(1.0, max(0.0, d / t))
        inside = self.own if self.own is not None else min(STEP_CAP, sum(self.subs.values()) / len(self.subs)) if self.subs else 0.0
        raw = min(RUN_CAP, (min(step, steps) - 1 + inside) / steps)
        self.value = max(self.value or 0.0, raw)
        self.stepped = True
        return round(self.value, 4)
