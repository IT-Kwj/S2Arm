// S2Arm（不是上游文件）：出包进行中与做完的页面（JobSessionView 的出包版，11-07 维护者「要让客户有参与感和期待感」）。
// 进行中：第 k / N 个平台、各平台排队情况；总用时、预计还需（倒数）与预计完成时刻；步骤清单（做完的打勾 + 实际用时，当前步高亮 +
// 进度条 + 本步已用，后面的排队）；详细记录收起。时间推算用适配层 MilestoneEstimate（只用真读数：本机历史 / 本步实际速度，
// 10-25 维护者：没有本机记录就不显示整单预计，不编数字）。
// 做完：按平台给结果与下一步（macOS：开始游戏、在访达中显示；iPhone / iPad：装到 iPhone、在访达中显示 .ipa；没成的：原因 + 复制错误摘要）。
// 游戏头部、内容边距与底栏沿用出包设置页；下面保留真实进度、结果和磁盘预算。
import AppKit
import SwiftUI
import NXCore
import NXModel
import NXLauncher
import S2ArmAppleAdapter

struct ExportSessionView: View {
    @ObservedObject var model: S2ArmLauncherModel
    @ObservedObject var covers: CoverCache
    @EnvironmentObject var loc: Localizer
    let session: JobSession
    let run: ExportRun
    /// 打开装机页。
    let install: (String) -> Void
    /// 打开释放空间。
    let freeSpace: (String) -> Void
    let uiLanguage: String
    @State private var logOpen = false
    @State private var copied: ExportPlatform?

    private var finished: JobOutcome.State? {
        if case .finished(let state) = session.phase { return state }
        return nil
    }

    private var statusText: String {
        switch session.phase {
        case .running: return loc.t("s2arm.export.running")
        case .stopping: return loc.t("s2arm.job.stopping")
        case .finished(.completed): return loc.t("s2arm.job.done.export")
        case .finished(.cancelled): return loc.t("s2arm.job.cancelled")
        case .finished: return onlyPushFailed ? x("fail.android.title") : loc.t(run.outcomes.values.contains { $0.state == .completed } ? "s2arm.export.partial" : "s2arm.job.failed")
        }
    }

    private var statusColor: Color {
        switch session.phase {
        case .running, .stopping: return LauncherTheme.Colors.progress
        case .finished(.completed): return LauncherPalette.ready
        case .finished(.cancelled): return LauncherPalette.unbuilt
        case .finished: return LauncherPalette.danger
        }
    }

    /// 这次出包是导出确认页「开始」先做的那一步（还没做好 iPhone 版）：说明照导出写，出完自动接着导出 / 逐台导入
    private var exportMode: Bool { model.exportAfterPack[session.gameID ?? ""] != nil || (model.selfSigning && model.phoneSession?.kind == .install) }
    private func x(_ id: String) -> String { BackendText.launcherText("export." + id, language: uiLanguage) }
    /// 出完正在接着装 / 导出（导出确认页那一单还在跑）：按钮写「查看进度」，点了回到那一单的结果；否则「导出…」打开确认页
    private var followUpRunning: Bool {
        let gid = session.gameID ?? ""
        return model.exportAfterPack[gid] != nil   // 出完马上接着做、还没轮到
            || model.exportFlows[gid].map { $0.started >= session.started && ($0.running || ($0.folder && model.phoneBusy)) } == true
    }
    private var exportButtonTitle: String {
        BackendText.launcherText(followUpRunning ? "exportsheet.viewProgress" : "exportsheet.open", language: uiLanguage)
    }
    private var afterBuildNote: String {
        let gid = session.gameID ?? ""
        // 出完已经接着做了（计划交给了 exportFlows）：按那一单；还在出：按记下的计划；都没有 = 单独出的包，告诉玩家下一步点「导出…」
        let flow = model.exportFlows[gid].flatMap { $0.started >= session.started ? $0 : nil }
        guard let folder = model.exportAfterPack[gid].map({ $0.devices.isEmpty }) ?? flow?.folder else {
            return BackendText.launcherText("exportsheet.afterBuild", language: uiLanguage)
        }
        return BackendText.launcherText(folder ? "exportsheet.afterBuild.folder" : "exportsheet.afterBuild.devices", language: uiLanguage)
    }

    var body: some View {
        ExportPageLayout {
            VStack(alignment: .leading, spacing: 32) {
                if let game { ExportGameHeader(model: model, covers: covers, game: game, editable: false) }
                VStack(alignment: .leading, spacing: 24) {
                    if succeeded.isEmpty { heading }
                    if finished == nil {
                        TimelineView(.periodic(from: .now, by: 1)) { timeline in
                            VStack(alignment: .leading, spacing: 24) {
                                overall(at: timeline.date)
                                steps(at: timeline.date)
                            }
                        }
                    } else {
                        results
                    }
                    if let space = session.space { spaceCard(space) }
                    log
                }
                .frame(maxWidth: LauncherTheme.Metrics.pageWidth, alignment: .leading)
            }
        } actions: {
            actionBar
        }
    }

    // ---- heading: status and platform queue ----

    private var heading: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .firstTextBaseline, spacing: 8) {
                SessionStatusLine(text: statusText, color: statusColor, finished: finished)
                if finished == nil {   // 只出一个平台就只写平台名，不写「第 1 / 1 个」
                    Text("·").font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary)
                    Text((run.platforms.count > 1 ? String(format: loc.t("s2arm.export.platformOf"), run.index + 1, run.platforms.count, platformName(run.current)) : platformName(run.current)))
                        .font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary)
                        .accessibilityIdentifier("export.platformOf")
                }
            }
            .lineLimit(1).accessibilityElement(children: .combine)
            if finished == .failed, run.platforms.count == 1, !onlyPushFailed {   // 哪个平台没成：标题下的副标题
                Text(platformName(run.platforms[0])).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary)
                    .padding(.leading, ResultLayout.indent).padding(.top, -LauncherTheme.Space.small)
            }
            if run.platforms.count > 1 {
                HStack(spacing: 8) {
                    ForEach(Array(run.platforms.enumerated()), id: \.element) { k, platform in pill(k, platform) }
                }
            }
        }
    }

    // ---- disk space ----

    private func spaceCard(_ space: PackSpace) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(x("space.title")).font(LauncherTheme.TypeStyle.detailStrong)
            if let need = space.need, let free = space.free, free > 0 {
                GeometryReader { g in
                    ZStack(alignment: .leading) {
                        Capsule(style: .circular).fill(LauncherTheme.Colors.hover)
                        Capsule(style: .circular).fill(need > free ? LauncherPalette.danger : LauncherTheme.Colors.progress)
                            .frame(width: max(4, g.size.width * min(1, Double(need) / Double(free))))
                    }
                }
                .frame(height: LauncherTheme.Metrics.progressHeight)
            }
            HStack {
                spaceFigure(x("space.need"), space.need)
                Spacer()
                spaceFigure(x("space.free"), space.free)
            }
            if space.basis == "rule" {
                Text(x("space.basis." + space.basis)).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private func spaceFigure(_ label: String, _ bytes: Int64?) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(label).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary)
            Text(bytes.map { ByteCountFormatter.string(fromByteCount: $0, countStyle: .file) } ?? "-").font(LauncherTheme.TypeStyle.section).monospacedDigit()
        }
    }

    private func platformName(_ p: ExportPlatform) -> String { p.title(loc) }

    /// 一个平台的排队情况：做完（勾 + 用时）、在做（转圈）、排队、没成。
    private func pill(_ k: Int, _ platform: ExportPlatform) -> some View {
        let outcome = run.outcomes[platform]
        let active = outcome == nil && k == run.index && finished == nil
        let (symbol, color): (String, Color) = {
            switch outcome?.state {
            case .completed?: return ("checkmark.circle.fill", LauncherPalette.ready)
            case .failed?, .interrupted?, .paused?: return ("exclamationmark.circle.fill", LauncherPalette.danger)   // paused：平台结局不会是它（作业层 stepEnded 只给 completed / failed / cancelled）
            case .cancelled?: return ("minus.circle", LauncherPalette.unbuilt)
            case nil: return (active ? "circle.dotted" : "circle", active ? LauncherTheme.Colors.progress : LauncherPalette.unbuilt)
            }
        }()
        let detail = outcome.map { $0.state == .completed ? clock($0.seconds) : "" } ?? (active ? "" : loc.t("s2arm.export.queued"))
        return HStack(spacing: 8) {
            Image(systemName: symbol).font(.system(size: LauncherTheme.IconSize.small, weight: .semibold)).foregroundStyle(color)
            Text(platformName(platform)).font(LauncherTheme.TypeStyle.detailStrong)
            if !detail.isEmpty { Text(detail).font(LauncherTheme.TypeStyle.caption).monospacedDigit().foregroundStyle(.secondary) }
        }
        .padding(.horizontal, 12).padding(.vertical, 8)
        .background(active ? LauncherTheme.Colors.hover : LauncherTheme.Colors.card, in: Capsule(style: .circular))
        .accessibilityElement(children: .combine)
    }

    // ---- timing: elapsed, time left, done at ----

    private func estimate(at now: Date) -> MilestoneEstimate {
        session.progress.estimate(at: now)
    }

    /// 这一步在整单里占的比重：各步都有本机记录就按时间算，否则每步一样重（不编时间）。
    private func weights(_ plan: [Milestone]) -> [Double] {
        let measured = plan.map { $0.measured ?? -1 }
        return measured.contains(-1) || measured.reduce(0, +) <= 0 ? plan.map { _ in 1 } : measured.map { max($0, 1) }
    }

    /// 第 k 步的填充：作业层给了整单进度（overall）就按同一套权重从它切出这一段，各段和大百分比永远一致、只增不减；没有时照旧按估计
    private func fill(_ k: Int, _ e: MilestoneEstimate, weights w: [Double]) -> Double {
        guard let o = session.progress.overall, k < w.count else { return e.fill(k) }
        let total = w.reduce(0, +), before = w[..<k].reduce(0, +)
        return w[k] > 0 && total > 0 ? min(1, max(0, (o * total - before) / w[k])) : 0
    }

    /// 整单完成比例（多平台时算上前面做完的平台）。本平台这部分 = 作业层的 overall（没有时按各步估计）
    private func overallFraction(_ e: MilestoneEstimate, plan: [Milestone]) -> Double {
        let w = weights(plan), total = w.reduce(0, +)
        let thisPlatform = session.progress.overall ?? (total > 0 ? zip(plan.indices, w).reduce(0) { $0 + e.fill($1.0) * $1.1 } / total : 0)
        return min(1, (Double(run.index) + thisPlatform) / Double(max(1, run.platforms.count)))
    }

    @ViewBuilder private func overall(at now: Date) -> some View {
        let e = estimate(at: now)
        let plan = session.progress.track.plan
        let fraction = overallFraction(e, plan: plan)
        VStack(alignment: .leading, spacing: 16) {
            Text("\(Int(fraction * 100))%").font(LauncherTheme.TypeStyle.display).tracking(-1.4).monospacedDigit()
                .contentTransition(.numericText()).animation(.easeOut(duration: 0.5), value: Int(fraction * 100))
                .accessibilityLabel(x("overall")).accessibilityValue("\(Int(fraction * 100))%")
            if plan.isEmpty { LauncherProgressBar(value: fraction) } else { segmented(e, plan: plan) }   // 还没拿到步骤时也有一条空的进度条
            HStack(alignment: .top, spacing: 48) {
                figure(loc.t("s2arm.export.elapsed"), clock(now.timeIntervalSince(run.started)), note: "")
                if let left = e.remaining {
                    figure(loc.t(run.platforms.count > 1 ? "s2arm.export.remainingPlatform" : "s2arm.export.remaining"), duration(left), note: "", accent: true)
                        .accessibilityIdentifier("export.remaining")
                    figure(x("finishLabel"), time(now.addingTimeInterval(left)),
                           note: "")
                } else if let step = e.stepRemainingByRate {
                    figure(loc.t("s2arm.export.stepRemaining"), duration(step), note: "", accent: true)
                        .accessibilityIdentifier("export.remaining")
                }
                Spacer(minLength: 0)
            }
            if e.remaining == nil && e.stepRemainingByRate == nil && !plan.isEmpty {
                Text(loc.t("s2arm.export.noHistory")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    /// 整体进度条：一步一段，当前段上有一道光。
    private func segmented(_ e: MilestoneEstimate, plan: [Milestone]) -> some View {
        let w = weights(plan), total = max(w.reduce(0, +), 1)
        return GeometryReader { g in
            HStack(spacing: 4) {
                ForEach(Array(plan.enumerated()), id: \.element.id) { k, m in
                    let width = max(10, (g.size.width - 3 * Double(plan.count - 1)) * w[k] / total)
                    ZStack(alignment: .leading) {
                        Rectangle().fill(LauncherTheme.Colors.active)
                        Rectangle().fill(LauncherTheme.Colors.progress).frame(width: width * fill(k, e, weights: w))
                            .animation(.easeOut(duration: 0.9), value: fill(k, e, weights: w))
                        if k == e.index { ProgressSweep() }
                    }
                    .frame(width: width)
                    .clipShape(Capsule(style: .circular))
                    .accessibilityLabel(loc.backend(m.label))
                }
            }
        }
        .frame(height: LauncherTheme.Metrics.progressHeight)
    }

    private func figure(_ label: String, _ value: String, note: String, accent: Bool = false) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(label).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary)
            Text(value).font(LauncherTheme.TypeStyle.panelTitle).monospacedDigit()
                .foregroundStyle(accent ? LauncherPalette.cream : .primary)
            if !note.isEmpty { Text(note).font(LauncherTheme.TypeStyle.detail).monospacedDigit().foregroundStyle(.secondary) }
        }
        .accessibilityElement(children: .combine)
    }

    // ---- steps ----

    @ViewBuilder private func steps(at now: Date) -> some View {
        let track = session.progress.track
        let e = estimate(at: now)
        VStack(alignment: .leading, spacing: 0) {
            if track.plan.isEmpty {
                HStack(spacing: 12) {
                    LauncherSpinner()
                    Text(session.stage.isEmpty ? loc.t("s2arm.export.waiting") : loc.backend(session.stage)).font(LauncherTheme.TypeStyle.section)
                }
            }
            ForEach(Array(track.plan.enumerated()), id: \.element.id) { k, m in
                stepRow(k, m, current: track.index, e: e, now: now, last: k == track.plan.count - 1)
            }
        }
    }

    @ViewBuilder private func stepRow(_ k: Int, _ m: Milestone, current: Int?, e: MilestoneEstimate, now: Date, last: Bool) -> some View {
        let track = session.progress.track
        let state: StepState = current.map { k < $0 ? .done : (k == $0 ? .running : .pending) } ?? .pending
        let skipped = state == .done && track.started[m.id] == nil
        HStack(alignment: .top, spacing: 12) {
            VStack(spacing: 0) {
                Group {
                    switch state {
                    case .done:
                        Image(systemName: skipped ? "arrow.uturn.right.circle" : "checkmark.circle.fill")
                            .font(.system(size: LauncherTheme.IconSize.row)).foregroundStyle(skipped ? LauncherPalette.unbuilt : LauncherPalette.ready)
                            .transition(.scale(scale: 0.4).combined(with: .opacity))
                    case .running: PulseDot()
                    default: Circle().strokeBorder(LauncherTheme.Colors.borderStrong, lineWidth: 1.5).frame(width: 14, height: 14)
                    }
                }
                .frame(width: 26, height: 26)
                if !last { Rectangle().fill(LauncherTheme.Colors.hover).frame(width: 1).frame(maxHeight: .infinity) }
            }
            VStack(alignment: .leading, spacing: 4) {
                HStack(spacing: 8) {
                    Text(loc.backend(m.label)).font(state == .running ? LauncherTheme.TypeStyle.section : LauncherTheme.TypeStyle.body)
                        .foregroundStyle(state == .running ? .primary : .secondary)   // 只有正在做的这步是亮的
                    if m.reuse == true {
                        Text(loc.t("s2arm.export.reuse")).font(LauncherTheme.TypeStyle.captionStrong).foregroundStyle(LauncherPalette.ready)
                            .padding(.horizontal, 8).padding(.vertical, 2)
                            .background(LauncherPalette.ready.opacity(0.12), in: Capsule(style: .circular))
                    }
                    Spacer(minLength: 12)
                    stepTime(k, m, state: state, e: e)
                }
                if !m.purpose.isEmpty {
                    Text(loc.backend(m.purpose)).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
                if state == .running { stepProgress(k, m, e: e, now: now) }
            }
            .padding(.bottom, last ? 0 : 16)
        }
        .fixedSize(horizontal: false, vertical: true)
        .animation(.spring(response: 0.42, dampingFraction: 0.72), value: state)
        .accessibilityElement(children: .combine)
    }

    @ViewBuilder private func stepTime(_ k: Int, _ m: Milestone, state: StepState, e: MilestoneEstimate) -> some View {
        let text: String = {
            switch state {
            case .done: return session.progress.track.duration(m.id).map(clock) ?? loc.t("s2arm.export.skipped")
            case .running: return String(format: loc.t("s2arm.export.stepElapsed"), clock(e.stepElapsed))
            default: return m.measured.flatMap { $0 > 0 ? x("step.expected").replacingOccurrences(of: "{0}", with: duration($0)) : nil } ?? ""
            }
        }()
        Text(text).font(LauncherTheme.TypeStyle.detail).monospacedDigit().foregroundStyle(.secondary).lineLimit(1)
    }

    /// 当前步：单项进度条、百分比 / 数量 / 速度 / 还需，再加作业此刻在做什么（真实作业消息）。
    private func stepProgress(_ k: Int, _ m: Milestone, e: MilestoneEstimate, now: Date) -> some View {
        let p = session.progress
        let value = p.fraction ?? (m.measured != nil ? e.fill(k) : nil)
        let left = e.stepRemainingByRate.map { x("step.left").replacingOccurrences(of: "{0}", with: duration($0)) }
        // 上次前进 N 秒前（#1770）：计数停着、这个数一直涨 = 真卡住；隔几秒就归零 = 后台在走
        let moved = p.sinceAdvance(at: now).map { x("step.advanced").replacingOccurrences(of: "{0}", with: clock(max(1, $0))) }
        let parts = [p.fraction.map { "\(Int($0 * 100))%" }, p.unit == "%" ? "" : p.countText, p.unit == "B" ? p.rateText : "", left, moved]
        let detail = parts.compactMap { $0 }.filter { !$0.isEmpty }.joined(separator: " · ")
        return VStack(alignment: .leading, spacing: 6) {
            ZStack(alignment: .leading) {
                LauncherProgressBar(value: value)
                if value != nil { ProgressSweep().frame(height: 6).clipShape(Capsule(style: .circular)) }
            }
            .padding(.top, 6)
            // 这两行随作业事件有无、长短在变：恒占一行、不换行（空时透明占位），下面的步骤和日志不跟着上下跳
            Text(detail.isEmpty ? " " : detail).font(LauncherTheme.TypeStyle.detail).monospacedDigit().foregroundStyle(.secondary).lineLimit(1)
            let showMessage = !session.message.isEmpty && session.message != m.label && session.message != session.stage
            Text(showMessage ? loc.backend(session.message) : " ").font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherTheme.Colors.secondary).lineLimit(1).truncationMode(.middle)
                .id(session.message).transition(.opacity).animation(.easeOut(duration: 0.25), value: session.message)
        }
    }

    // ---- results ----

    private var game: GameSummary? { model.games.first { $0.id == session.gameID } }

    private var succeeded: [ExportPlatform] {
        guard finished != nil else { return [] }
        return run.platforms.filter { run.outcomes[$0]?.state == .completed }
    }

    /// 结果：有做成的平台就是庆祝页（封章、大字、成果数字、下一步按钮）；没成的平台在下面列原因。
    private var results: some View {
        VStack(alignment: .leading, spacing: 32) {
            if !succeeded.isEmpty {
                LauncherHeadingLine {
                    ResultTitle(text: finished == .completed ? x("done.title") : statusText) { SuccessSeal() }
                } subtitle: {
                    let subtitle = Self.subtitleID(succeeded).map(x) ?? androidSubtitle   // 只有安卓成了：按装没装上写（不落进 Mac「开玩」的写法）
                    Text(subtitle).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary)
                }
                if let boost = succeeded.compactMap({ run.outcomes[$0]?.boost }).first(where: { $0.values.contains { $0 > 0 } }) {
                    BoostBanner(boost: boost, text: { BackendText.launcherText($0, language: uiLanguage) })   // 自动配好了金手指 / 补丁：S 级加强生效（开不开玩家在启动设置里定）。横幅里的键已带「export.」前缀，不能再过 x（v0.4.0 候选完成页显示成 [export.export.boost.title]）
                }
                // 补丁打入结果（11-14）：逐条列打上 / 没打上（带原因）；两端都出了就分 Mac / iPhone 写
                SGradeResultView(results: succeeded.compactMap { p in run.outcomes[p].map { o in var r = o.sgrade; r.cheats = 0; return SGradeGameResult(name: p == .ios ? "iPhone" : p == .tvos ? "Apple TV" : p == .android ? platformName(p) : "Mac", outcome: r) } },   // 金手指条数横幅里已写
                                 text: { BackendText.launcherText($0, language: uiLanguage) })
                ForEach(succeeded, id: \.self) { platform in success(platform) }
            }
            let others = run.platforms.filter { !succeeded.contains($0) }
            if !others.isEmpty, !(run.platforms.count == 1 && finished == .cancelled) {   // 只有一个平台、自己取消的：标题已经说完了
                CardGroup(succeeded.isEmpty ? "" : loc.t("s2arm.export.results")) {
                    ForEach(Array(others.enumerated()), id: \.element) { k, platform in
                        if k > 0 { CardDivider() }
                        resultRow(platform)
                    }
                }
            }
        }
        .padding(.leading, ResultLayout.indent)   // 成功、失败都和标题的文字同一条左缘，图标挂在左边
    }

    private func success(_ platform: ExportPlatform) -> some View {
        let o = run.outcomes[platform]!
        return VStack(alignment: .leading, spacing: 24) {
            if run.platforms.count > 1 { Text(platformName(platform)).font(LauncherTheme.TypeStyle.section) }
            HStack(alignment: .top, spacing: 48) {
                bigStat(x("done.time"), clock(o.seconds))
                if let bytes = o.appBytes { bigStat(x(platform == .mac ? "done.macSize" : platform == .android ? "done.android.size" : "done.ipa"), size(bytes)) }   // 安卓：两个文件共（outputBytes）
                if platform != .mac, platform != .android, let bytes = o.packBytes { bigStat(x("done.pack"), size(bytes)) }
                Spacer(minLength: 0)
            }
            if !o.notes.isEmpty {   // 降级继续的玩家提示（作业层原句，按界面语言翻；#2408 繁体界面曾显示简体）：出成了照常给按钮，这里说清哪里用了兼容做法
                VStack(alignment: .leading, spacing: 8) {
                    Label(x("done.notes"), systemImage: "exclamationmark.triangle.fill").font(LauncherTheme.TypeStyle.section).foregroundStyle(LauncherPalette.warning)
                    ForEach(o.notes, id: \.self) { note in
                        Text(loc.backend(note)).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    }
                }
                .launcherNotice()
                .accessibilityElement(children: .combine).accessibilityIdentifier("result.\(platform == .ios ? "ios" : "mac").notes")
            }
            if run.platforms.count > 1 {
                successActions(platform).frame(maxWidth: .infinity, alignment: .trailing)
            }
            if platform == .android { androidNext(o) }   // 安卓：拿到的两个文件 + 推了说打开 S2Arm、没推说怎么装到手机三步（不是 iOS 的签名 / 导出那一套）
            if platform == .ios {   // 出好 iPhone 版后下一步：导出确认页要接着做的写它接着做什么；单独出包的告诉玩家点「导出…」
                Text(LauncherCopy.note(afterBuildNote)).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    /// 只有安卓成了时的副标题：推到手机了「已推到你的安卓手机」（打开 S2Arm 自动导入那句在正文，副标题一行放不下），没推「安卓包出好了」
    private var androidSubtitle: String { x(AndroidResult.subtitle(installedSerial: run.outcomes[.android]?.installedSerial)) }

    /// 安卓成功后：写清拿到的两个文件；推到手机了只说打开 S2Arm 自动导入，没推列「怎么装到手机」三步
    @ViewBuilder private func androidNext(_ o: ExportRun.Outcome) -> some View {
        if let names = AndroidResult.fileNames(s2arm: o.s2arm, img: o.img) {
            Text(x("done.android.files").replacingOccurrences(of: "{0}", with: names.s2arm).replacingOccurrences(of: "{1}", with: names.img))
                .font(LauncherTheme.TypeStyle.section).fixedSize(horizontal: false, vertical: true).textSelection(.enabled)
                .accessibilityIdentifier("result.android.files")
        }
        if let serial = o.installedSerial, !serial.isEmpty {
            Text(LauncherCopy.note(x("done.android.pushedNext"))).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        } else {
            androidHowto
        }
    }

    /// 「怎么装到手机」三步（首次装一次通用 App → 两个文件拷进「放这里导入」→ 打开 S2Arm 自动导入）+「打开下载页」；成功页没推、推送失败页共用
    private var androidHowto: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(x("done.android.howto")).launcherLabel()
            LauncherGuideSteps((1...3).map { LauncherCopy.note(x("done.android.howto.\($0)").trimmingCharacters(in: CharacterSet(charactersIn: "①②③ "))) },
                               link: (step: 1, title: x("done.android.download"), url: AndroidResult.downloadPage, id: "result.android.download")).textSelection(.enabled)
        }
        .accessibilityElement(children: .contain).accessibilityIdentifier("result.android.howto")
    }

    private func successActions(_ platform: ExportPlatform) -> some View {
        let outcome = run.outcomes[platform]
        return HStack(spacing: 12) {
            if platform == .ios, let ipa = outcome?.ipa, !ipa.isEmpty {
                finderButton(loc.t("s2arm.export.revealIpa")) { model.revealIpa(ipa) }
            }
            if platform != .android, let game { finderButton(loc.t("s2arm.export.openGameFolder")) { model.reveal(game) } }   // 安卓的两个文件不在游戏文件夹里：主按钮直接打开它们所在的文件夹
            switch Self.primaryAction(platform) {
            case .revealAndroidFiles:
                Button { model.revealAndroidFiles(AndroidResult.folder(folder: outcome?.folder, s2arm: outcome?.s2arm)) } label: {
                    Label(x("done.android.reveal"), systemImage: "folder")
                }
                .controllerButtonStyle(LauncherPrimaryButtonStyle(prominent: true)).keyboardShortcut(.defaultAction)
                .controllerID("result.android.reveal").controllerShortcut(.rightTrigger, focused: run.platforms.count > 1)
            case .exportIOS:
                Button { install(session.gameID ?? "") } label: {   // 打开导出确认页（签名 → 出法 → 设备多选），不再直接推
                    Label(exportButtonTitle, systemImage: followUpRunning ? "arrow.right" : "square.and.arrow.up")
                }
                .controllerButtonStyle(LauncherPrimaryButtonStyle(prominent: true)).keyboardShortcut(.defaultAction)
                .controllerID("result.ios.install").controllerShortcut(.rightTrigger, focused: run.platforms.count > 1)
            case .installAppleTV:   // Apple TV：装到电视（tvInstall 作业）
                Button { if let game { model.installAppleTV(game) } } label: {
                    Label(x("installAppleTV"), systemImage: "appletv")
                }
                .controllerButtonStyle(LauncherPrimaryButtonStyle(prominent: true))
                .controllerID("result.tvos.install").controllerShortcut(.rightTrigger, focused: run.platforms.count > 1)
            case .play:
                Button { if let game { model.backToLibrary(); model.play(game, uiLanguage: uiLanguage) } } label: {
                    Label(loc.t("library.play"), systemImage: "play.fill")
                }
                .controllerButtonStyle(LauncherPrimaryButtonStyle(prominent: true)).disabled(game.map { !model.canPlay($0.id) } ?? true)   // 开局判据（正在玩别的款时置灰）
                .controllerID("result.mac.play").controllerShortcut(.rightTrigger, focused: run.platforms.count > 1)
            }
        }
    }

    private func finderButton(_ title: String, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Label(title, systemImage: "folder")
        }
        .controllerButtonStyle(LauncherSecondaryButtonStyle(prominent: true))
    }

    private func bigStat(_ label: String, _ value: String) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(label).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary)
            Text(value).font(LauncherTheme.TypeStyle.panelTitle).monospacedDigit()
        }
        .accessibilityElement(children: .combine)
    }

    private func size(_ bytes: Int64) -> String { ByteCountFormatter.string(fromByteCount: bytes, countStyle: .file) }

    /// 出包结束的时刻：各平台用时加起来（做完以后页面不再走表）。
    private var lastEnd: Date { run.started.addingTimeInterval(run.outcomes.values.reduce(0) { $0 + $1.seconds }) }

    @ViewBuilder private func resultRow(_ platform: ExportPlatform) -> some View {
        let outcome = run.outcomes[platform]
        let name = platformName(platform)
        switch outcome?.state {
        case .completed?:
            CardRow(name, detail: String(format: loc.t("s2arm.export.readyTook"), clock(outcome!.seconds)), dot: LauncherPalette.ready) {
                HStack(spacing: 8) {
                    if platform == .mac {
                        Button(loc.t("library.play")) { if let game { model.backToLibrary(); model.play(game, uiLanguage: uiLanguage) } }
                            .disabled(game.map { !model.canPlay($0.id) } ?? true)
                            .controllerID("result.mac.play").controllerShortcut(.rightTrigger, focused: true)
                        if let game { Button(loc.t("s2arm.export.openGameFolder")) { model.reveal(game) } }
                    } else if platform == .android {
                        Button(x("done.android.reveal")) { model.revealAndroidFiles(AndroidResult.folder(folder: outcome?.folder, s2arm: outcome?.s2arm)) }
                            .controllerID("result.android.reveal").controllerShortcut(.rightTrigger, focused: true)
                    } else if platform == .tvos {
                        Button(x("installAppleTV")) { if let game { model.installAppleTV(game) } }
                            .controllerID("result.tvos.install").controllerShortcut(.rightTrigger, focused: true)
                        if let game { Button(loc.t("s2arm.export.openGameFolder")) { model.reveal(game) } }
                    } else {
                        Button(exportButtonTitle) { install(session.gameID ?? "") }
                            .controllerID("result.ios.install").controllerShortcut(.rightTrigger, focused: true)
                        if let ipa = outcome?.ipa, !ipa.isEmpty { Button(loc.t("s2arm.export.revealIpa")) { model.revealIpa(ipa) } }
                        if let game { Button(loc.t("s2arm.export.openGameFolder")) { model.reveal(game) } }
                    }
                }
                .launcherRowControls()
            }
        case .cancelled?, nil:
            CardRow(name, detail: loc.t(outcome == nil ? "s2arm.export.notStarted" : "s2arm.job.cancelled")) { EmptyView() }
        case .some:
            failureRow(platform, name: name, outcome: outcome!)
        }
    }

    /// 只出安卓、包也好了，只差推到手机：页标题直接写这件事，不写笼统的「失败」
    private var onlyPushFailed: Bool { run.platforms == [.android] && run.outcomes[.android]?.code == AndroidResult.pushFailedCode }

    /// 没成：人话原因、下一步、能重试；错误摘要带齐电脑和游戏信息，告诉玩家发到哪。
    private func failureRow(_ platform: ExportPlatform, name: String, outcome: ExportRun.Outcome) -> some View {
        let pushFailed = platform == .android && outcome.code == AndroidResult.pushFailedCode   // 两个文件是好的、只有推到手机没成：不给整包重来，给「重新推到手机」
        let folder = AndroidResult.folder(folder: outcome.folder, s2arm: outcome.s2arm)
        let full = outcome.code == "disk_full"   // 空间不够：先腾空间才有用，主按钮换成「释放空间」
        return VStack(alignment: .leading, spacing: LauncherTheme.Space.large) {
            VStack(alignment: .leading, spacing: LauncherTheme.Space.small) {   // 哪个平台 → 为什么 → 怎么办，三句挨着；和按钮隔开
                if run.platforms.count > 1 { Text(name).font(LauncherTheme.TypeStyle.section) }   // 只出一个平台时，平台名已经写在标题下面
                if !onlyPushFailed {   // 只有这一件事时标题已经写了，不再重复
                    Text(pushFailed ? x("fail.android.title") : loc.backend(outcome.message.isEmpty ? JobOutcome.interruptedMessage : outcome.message))
                        .font(run.platforms.count > 1 ? LauncherTheme.TypeStyle.body : LauncherTheme.TypeStyle.section).fixedSize(horizontal: false, vertical: true)
                }
                if pushFailed {
                    androidPushFailure(outcome, folder: folder)
                } else if !outcome.suggestion.isEmpty {
                    Text(LauncherCopy.note(loc.backend(outcome.suggestion))).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
            }
            LauncherFlowRow(spacing: 12, rowSpacing: 8) {   // 主按钮在最左，和文字同一条左缘；放不下就折行
                if pushFailed {
                    // 照原请求再出一次、推到同一台手机（facts.serial；没给就按出包页当前选的那台）
                    Button(x("fail.android.repush")) { if let game { model.export(game, platforms: [.android], androidSerial: outcome.installSerial) } }
                        .controllerButtonStyle(LauncherPrimaryButtonStyle(capsule: true)).controllerShortcut(.rightTrigger, focused: true).controllerID("result.android.repush")
                } else if full {
                    Button(x("fix.space")) { freeSpace(session.gameID ?? "") }.controllerButtonStyle(LauncherPrimaryButtonStyle(capsule: true)).controllerShortcut(.rightTrigger, focused: true)
                    Button(x("fail.retry")) { if let game { model.export(game, platforms: [platform]) } }.controllerButtonStyle(LauncherSecondaryButtonStyle(capsule: true))
                    Button(x("fix.continue")) { if let game { model.export(game, platforms: [platform], spaceOverride: true) } }.controllerButtonStyle(LauncherSecondaryButtonStyle(capsule: true))
                } else {
                    Button(x("fail.retry")) { if let game { model.export(game, platforms: [platform]) } }.controllerButtonStyle(LauncherPrimaryButtonStyle(capsule: true)).controllerShortcut(.rightTrigger, focused: true)
                }
                if pushFailed, folder != nil { Button { model.revealAndroidFiles(folder) } label: { Label(x("done.android.reveal"), systemImage: "folder") }.controllerButtonStyle(LauncherSecondaryButtonStyle(capsule: true)) }
                // 剃刀 M4：出包前不再按前端的环境检查结果挡人；作业因环境缺东西失败时（作业层错误码），这里给环境检查页的入口
                if let code = outcome.code, S2ArmLauncherModel.environmentCodes.contains(code) {
                    Button(loc.t("s2arm.env.title")) { model.showEnvironment = true }.controllerButtonStyle(LauncherSecondaryButtonStyle(capsule: true))
                }
                Button(copied == platform ? loc.t("s2arm.export.copied") : loc.t("s2arm.export.copyError")) {
                    let fallback = S2ArmLauncherModel.reportUnavailable(loc.backend(outcome.message), code: outcome.code)
                    Task {
                        await model.copyErrorReport(platform: name, gameID: session.gameID, operations: [Self.reportOperation(platform)], fallback: fallback)
                        copied = platform
                        try? await Task.sleep(for: .seconds(2))
                        if copied == platform { copied = nil }
                    }
                }
                .controllerButtonStyle(LauncherSecondaryButtonStyle(capsule: true))
            }
            if pushFailed { androidHowto.padding(.top, LauncherTheme.Space.small) }   // 先给「重新推」，自己拷的三步放后面
            Rectangle().fill(LauncherTheme.Colors.divider).frame(height: 1).accessibilityHidden(true)   // 找我们是最后一步，和这一页的事隔开
            HStack(spacing: 8) {
                Text(x("fail.feedback")).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                Link(x("fail.github"), destination: URL(string: "https://github.com/jhaizhou-ops/S2Arm/issues")!).font(LauncherTheme.TypeStyle.captionStrong).underline()
                Text("·").foregroundStyle(.secondary)
                Link(x("fail.x"), destination: URL(string: "https://x.com/happyjoejiang")!).font(LauncherTheme.TypeStyle.captionStrong).underline()
            }
        }
        .launcherRow(vertical: 0)   // 每行按内容宽度居中会让上下两个平台错开
    }

    /// 安卓推到手机失败（android_install_failed）：两个文件已出好在哪（facts.folder / s2arm），按 facts.reason 给一句下一步（没给 facts 按 other），
    /// 下面照列「怎么装到手机」三步：任何原因都能手动拷过去
    @ViewBuilder private func androidPushFailure(_ outcome: ExportRun.Outcome, folder: String?) -> some View {
        Text(LauncherCopy.note(x(AndroidResult.reasonKey(outcome.installReason)))).font(LauncherTheme.TypeStyle.body).fixedSize(horizontal: false, vertical: true)
            .accessibilityIdentifier("result.android.reason")
        Text(folder.map { x("fail.android.files").replacingOccurrences(of: "{0}", with: ($0 as NSString).abbreviatingWithTildeInPath) } ?? x("fail.android.filesLibrary"))
            .font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true).textSelection(.enabled)
    }

    // ---- log ----

    @ViewBuilder private var log: some View {
        if !session.log.isEmpty {
            VStack(alignment: .leading, spacing: 12) {
                Button { withAnimation(.easeInOut(duration: 0.18)) { logOpen.toggle() } } label: {
                    HStack(spacing: 6) {
                        Text(loc.t("s2arm.export.log")).font(LauncherTheme.TypeStyle.section).foregroundStyle(.secondary)
                        Image(systemName: "chevron.right").font(.system(size: LauncherTheme.IconSize.tiny, weight: .bold)).foregroundStyle(.secondary)
                            .rotationEffect(.degrees(logOpen ? 90 : 0))
                    }
                    .padding(.leading, 2).contentShape(Rectangle())
                }
                .controllerButtonStyle(.plain)
                if logOpen {
                    VStack(alignment: .leading, spacing: 6) {
                        ForEach(Array(session.log.suffix(80).enumerated()), id: \.offset) { _, line in
                            Text(loc.backendLine(line)).font(.mono(12)).foregroundStyle(.secondary)
                                .textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading)
                        }
                    }
                    .padding(.leading, 2)
                }
            }
        }
    }

    // ---- action bar ----

    private var actionBar: some View {
        HStack(spacing: 12) {
            if finished == nil {
                Text(loc.t("s2arm.export.hint")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            Spacer(minLength: 12)
            if finished == nil {
                Button { model.stop() } label: { Label(loc.t("s2arm.job.cancel"), systemImage: "stop.fill") }
                    .controllerButtonStyle(LauncherSecondaryButtonStyle(prominent: true)).disabled(session.phase == .stopping)
                    .keyboardShortcut(".", modifiers: .command)
                    .accessibilityLabel(loc.t("s2arm.job.cancel"))
                    .controllerID("export.session.cancel").controllerShortcut(.rightTrigger)
                Button(x("running.back")) { model.sessionHidden = true }   // 出包照常在后台跑：离开是平常操作，取消才是少见的那个
                    .controllerButtonStyle(LauncherPrimaryButtonStyle(prominent: true))
                    .controllerID("export.session.background").controllerShortcut(.back)
                    .launcherTooltip(BackendText.launcherText("install.background", language: loc.lang.sharedCode), placement: .above)
            } else if run.platforms.count == 1, let platform = succeeded.first {
                Button(loc.t("s2arm.play.back")) { model.backToLibrary() }
                    .controllerButtonStyle(LauncherSecondaryButtonStyle(prominent: true))
                    .controllerID("export.session.back").controllerShortcut(.back)
                successActions(platform)
            } else {
                let back = Button(loc.t("s2arm.play.back")) { model.backToLibrary() }
                Group {   // 上面已有主按钮（重试、开玩、导出…）时，返回是次要按钮
                    if finished == .cancelled && succeeded.isEmpty { back.controllerButtonStyle(LauncherPrimaryButtonStyle(prominent: true)) }
                    else { back.controllerButtonStyle(LauncherSecondaryButtonStyle(prominent: true)) }
                }
                    .accessibilityLabel(loc.t("s2arm.play.back"))
                    .controllerID("export.session.back").controllerShortcut(.rightTrigger, .back, focused: !succeeded.isEmpty)
            }
        }
    }

    // ---- time text ----

    /// 用时：「4 分 12 秒」/「4m 12s」。
    private func clock(_ seconds: Double) -> String { duration(seconds, exact: true) }

    /// 剩余：一分钟以上只写到分（倒数时不让秒数跳），「约 6 分钟」/「6 min」。
    private func duration(_ seconds: Double, exact: Bool = false) -> String {
        let s = max(0, Int(seconds.rounded()))
        return Self.duration(seconds: s, exact: exact, language: loc.lang.sharedCode)
    }

    /// 时长的写法在共享文案表 duration.*（两端同一份，跟随界面语言）：{0} {1} 是数字
    static func duration(seconds s: Int, exact: Bool, language: String) -> String {
        func f(_ id: String, _ a: Int, _ b: Int = 0) -> String {
            BackendText.launcherText("duration." + id, language: language).replacingOccurrences(of: "{0}", with: "\(a)").replacingOccurrences(of: "{1}", with: "\(b)")
        }
        if s >= 3600 { return f("hm", s / 3600, s % 3600 / 60) }
        if s >= 60 {
            let m = exact ? s / 60 : Int((Double(s) / 60).rounded(.up)), r = s % 60
            return exact ? f("ms", m, r) : f("m", m)
        }
        return f("s", s)
    }

    private func time(_ date: Date) -> String {
        let f = DateFormatter()
        f.locale = Locale(identifier: loc.lang.sharedCode)
        f.dateStyle = .none; f.timeStyle = .short
        return f.string(from: date)
    }
}

/// 「S 级加强生效」仪式（11-12 维护者：补丁自动打入、都给配置好，玩家开不开是玩家的事）：金色大 S 弹出 + 光环扩散 + 扫光 + 粒子迸发，
/// 下面列出这次自动配好的条数（金手指 / 帧率 / 宽屏 / 画面），并提示在启动设置里开。条数来自作业层出包结果 boost（pack/jobs/patches.py）。
struct BoostBanner: View {
    let boost: [String: Int]
    let text: (String) -> String
    @State private var shown = false
    @State private var sweep = false
    @State private var burst = false
    /// 测试离屏渲染用：直接画动画结束时的样子（ImageRenderer 不播动画）
    init(boost: [String: Int], text: @escaping (String) -> String, settled: Bool = false) {
        self.boost = boost; self.text = text
        _shown = State(initialValue: settled); _sweep = State(initialValue: settled); _burst = State(initialValue: settled)
    }
    private let gold = LauncherPalette.goldSheen

    private var emblem: some View {
        Image(nsImage: BrandArt.sGold).resizable().interpolation(.high).aspectRatio(contentMode: .fit).frame(width: LauncherTheme.IconSize.large, height: LauncherTheme.IconSize.large)
    }

    private var parts: [String] {
        [("cheats", "export.boost.cheats"), ("fps", "export.boost.fps"), ("widescreen", "export.boost.widescreen"), ("gfx", "export.boost.gfx")]
            .compactMap { key, id in (boost[key] ?? 0) > 0 ? text(id).replacingOccurrences(of: "{0}", with: "\(boost[key]!)") : nil }
    }

    var body: some View {
        HStack(alignment: .center, spacing: 16) {
            ZStack {
                ForEach(0..<14, id: \.self) { k in   // 粒子迸发：14 颗金色小星沿圆周飞出、淡出
                    let angle = Double(k) / 14 * 2 * .pi
                    Image(systemName: "sparkle").font(.system(size: k % 3 == 0 ? 9 : 6, weight: .bold)).foregroundStyle(gold)
                        .offset(x: burst ? cos(angle) * 44 : 0, y: burst ? sin(angle) * 44 : 0)
                        .opacity(burst ? 0 : (shown ? 1 : 0)).scaleEffect(burst ? 0.4 : 1)
                }
                Circle().strokeBorder(gold, lineWidth: 2).frame(width: 40, height: 40).scaleEffect(shown ? 1.9 : 0.8).opacity(shown ? 0 : 0.9)   // 光环扩散
                Circle().fill(LauncherPalette.gold.opacity(shown ? 0.22 : 0)).frame(width: 40, height: 40).blur(radius: 8)
                emblem
                    .overlay(   // 扫光：一道白光从左上扫到右下
                        LinearGradient(colors: [.clear, .white.opacity(0.85), .clear], startPoint: .leading, endPoint: .trailing)
                            .frame(width: 18).rotationEffect(.degrees(20)).offset(x: sweep ? 38 : -38)
                            .mask(emblem)
                    )
                    .scaleEffect(shown ? 1 : 0.2).rotationEffect(.degrees(shown ? 0 : -25)).opacity(shown ? 1 : 0)
            }
            .frame(width: 40, height: 40)
            .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 8) {
                Text(text("export.boost.title")).font(LauncherTheme.TypeStyle.panelTitle).foregroundStyle(gold)
                Text(parts.joined(separator: " · ")).font(LauncherTheme.TypeStyle.section)
                Text(text("export.boost.hint")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            .opacity(shown ? 1 : 0).offset(x: shown ? 0 : -16)
            Spacer(minLength: 0)
        }
        .padding(.vertical, 16).padding(.horizontal, 24)
        .background(RoundedRectangle(cornerRadius: LauncherTheme.Radius.large).fill(LauncherPalette.gold.opacity(0.08))
            .overlay(RoundedRectangle(cornerRadius: LauncherTheme.Radius.large).strokeBorder(LauncherPalette.gold.opacity(0.35), lineWidth: 1)))
        .accessibilityElement(children: .combine).accessibilityIdentifier("result.boost")
        .onAppear {
            withAnimation(.spring(response: 0.6, dampingFraction: 0.55).delay(0.35)) { shown = true }
            withAnimation(.easeOut(duration: 0.9).delay(0.45)) { burst = true }
            withAnimation(.easeInOut(duration: 0.9).delay(0.8)) { sweep = true }
        }
    }
}
