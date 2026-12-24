// S2Arm（不是上游文件）：批量出包清单页（v0.2.4，维护者批）。出包前：一批游戏、每款勾 iPhone / 安卓（Beta）/ Mac（可同时勾，表头全选）、一批共用的存放位置；
// 出包中 / 出完：每款的进度与成败、汇总、失败的重试、磁盘满暂停给「释放空间」、出好的直接「推到 iPhone」「在 Mac 上玩」。规则在 pack/jobs/batch.py。
import AppKit
import SwiftUI
import NXCore
import NXModel
import NXLauncher
import S2ArmAppleAdapter

struct BatchExportView: View {
    @ObservedObject var model: S2ArmLauncherModel
    @EnvironmentObject var loc: Localizer
    @ObservedObject var covers: CoverCache
    let install: (String) -> Void
    let freeSpace: (String) -> Void
    let uiLanguage: String

    var body: some View {
        VStack(spacing: 0) {
            ScrollView(.vertical) {
                VStack(alignment: .leading, spacing: 24) {
                    header
                    if model.batchState == nil { draftList } else { progressList }
                }
                .padding(.horizontal, 48).padding(.top, 24).padding(.bottom, 48)
                .frame(maxWidth: 960).frame(maxWidth: .infinity)
            }
            Rectangle().fill(LauncherTheme.Colors.border).frame(height: 1)
            actionBar
        }
        .onExitCommand { model.closeBatch() }
    }

    private func t(_ id: String) -> String { BackendText.launcherText("batch." + id, language: uiLanguage) }

    private var header: some View {
        VStack(alignment: .leading, spacing: 16) {
            Button { model.closeBatch() } label: { Label(loc.t("s2arm.export.back"), systemImage: "chevron.left").font(LauncherTheme.TypeStyle.detailStrong) }
                .controllerButtonStyle(LauncherSecondaryButtonStyle()).accessibilityIdentifier("batch.back")
            Text(t("title")).font(LauncherTheme.TypeStyle.page)
            if model.batchState != nil { summaryLine }
        }
    }

    // ---- 出包前 ----

    private var draftList: some View {
        VStack(alignment: .leading, spacing: 0) {
            locationRow
            CardDivider()
            HStack(spacing: LauncherTheme.Space.xLarge) {   // 「全选」各自对齐下面那一列的勾选框
                Text(t("game")).launcherLabel()
                Spacer(minLength: 12)
                allButton("iphone", "iPhone")
                if model.androidEnabled { allButton("android", t("android")) }
                allButton("mac", "Mac")
            }
            .padding(.horizontal, LauncherTheme.Metrics.rowInset).padding(.top, LauncherTheme.Space.section).padding(.bottom, LauncherTheme.Space.small)
            ForEach($model.batchDraft) { $row in
                HStack(spacing: LauncherTheme.Space.xLarge) {
                    HStack(spacing: 12) { cover(row.id)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(row.name).font(LauncherTheme.TypeStyle.section).lineLimit(1)
                        if let problem = row.problem {   // 只提示、不挡（v0.3.1）：照样能勾，出包时作业层核实
                            Text(problem == "keys" ? t("keys") : loc.backend(problem)).font(LauncherTheme.TypeStyle.detail).foregroundStyle(LauncherPalette.warning).lineLimit(2)
                        }
                    } }
                    Spacer(minLength: 0)
                    column("iPhone") { Toggle("iPhone", isOn: $row.iphone) }
                        .accessibilityIdentifier("batch.iphone." + row.id)
                    if model.androidEnabled {
                        column(t("android")) { Toggle(t("android"), isOn: $row.android) }
                            .accessibilityIdentifier("batch.android." + row.id)
                    }
                    column("Mac") { Toggle("Mac", isOn: $row.mac) }
                        .accessibilityIdentifier("batch.mac." + row.id)
                }
                .launcherRow()
                CardDivider()
            }
            if model.androidEnabled, model.batchDraft.contains(where: \.android) { androidRow }
            ForEach(model.batchUnrecognized) { source in
                HStack(spacing: 12) {
                    Image(systemName: "questionmark.square.dashed").font(.system(size: LauncherTheme.IconSize.status, weight: .light)).frame(width: 64, height: 36)
                    Text((source.path as NSString).lastPathComponent).font(LauncherTheme.TypeStyle.section).lineLimit(1)
                    Spacer(minLength: 12)
                    Text(t("unrecognized").replacingOccurrences(of: "{0}", with: loc.backend(source.reason))).font(LauncherTheme.TypeStyle.detail).foregroundStyle(LauncherPalette.danger).lineLimit(2)
                }
                .launcherRow()
                CardDivider()
            }
        }
        .launcherList()
    }

    /// 勾了安卓：推到哪台手机（同单款出包页那一行）+ 说清计划顶层的手机对这批每一款都生效、推送卡住时两个文件已出好
    private var androidRow: some View {
        VStack(alignment: .leading, spacing: 8) {
            AndroidPhoneRow(model: model, language: uiLanguage, id: "batch.android.phone")
            Text(LauncherCopy.note(t("android.serial"))).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("batch.android.serial")
        }
        .launcherRow()
    }

    /// 勾选框那一格和表头「全选 …」一样宽（按这个语言的字量），最后一列的右缘才和整页对齐
    private func column<Box: View>(_ label: String, @ViewBuilder _ box: () -> Box) -> some View {
        ZStack(alignment: .leading) {
            let spec = LauncherTheme.buttonSpec(.compact)
            Text(t("all") + " " + label).font(spec.font).padding(.horizontal, spec.horizontalPadding).fixedSize().frame(height: 1).hidden().accessibilityHidden(true)
            box().toggleStyle(PadToggleStyle(.checkbox)).font(LauncherTheme.TypeStyle.detail).fixedSize()
        }
    }
    private func allButton(_ platform: String, _ label: String) -> some View {
        Button { model.batchToggleAll(platform) } label: { Text(t("all") + " " + label) }
            .controllerButtonStyle(LauncherSecondaryButtonStyle(size: .compact)).accessibilityIdentifier("batch.all." + platform)
            .fixedSize()
    }

    /// 一批共用一个存放位置（游戏库结构 v3 的存放位置表，同单款出包页）
    private var locationRow: some View {
        StorageLocationRow(model: model, language: uiLanguage, id: "batch.location", selection: model.batchLocation) { model.batchLocation = $0 }
        .launcherRow()
        .onAppear { model.loadLocations() }
    }

    // ---- 出包中 / 出完 ----

    private var summaryLine: some View {
        let s = model.batchSummary
        let text = t("summary").replacingOccurrences(of: "{0}", with: "\(s["total"] as? Int ?? 0)")
            .replacingOccurrences(of: "{1}", with: "\(s["completed"] as? Int ?? 0)").replacingOccurrences(of: "{2}", with: "\(s["failed"] as? Int ?? 0)")
        return VStack(alignment: .leading, spacing: 6) {
            Text(text).font(LauncherTheme.TypeStyle.section)
            if let unsent = s["unsent"] as? Int, unsent > 0 {   // 出好了、只是没推上手机的款：单列一行、画黄，不算进失败（batch.py summary）
                Text(t("summary.unsent").replacingOccurrences(of: "{0}", with: "\(unsent)")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(LauncherPalette.warning)
                    .fixedSize(horizontal: false, vertical: true).accessibilityIdentifier("batch.summary.unsent")
            }
            if model.batchPaused == "disk_full" {
                Text(t("paused")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(LauncherPalette.warning).fixedSize(horizontal: false, vertical: true)
            } else if !model.batchRunning, model.batchStoppedAt > 0 {   // 上次没出完（启动器退出 / 取消）：停在第几款，「继续」只出还没出的（剃刀 H13）
                Text(t("stopped_at").replacingOccurrences(of: "{0}", with: "\(model.batchStoppedAt)")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            if let error = model.batchError {
                Text(t("stopped").replacingOccurrences(of: "{0}", with: loc.backend(error))).font(LauncherTheme.TypeStyle.detail).foregroundStyle(LauncherPalette.warning)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private var progressList: some View {
        VStack(alignment: .leading, spacing: 0) {
            ForEach(Array(model.batchItems.enumerated()), id: \.offset) { k, item in
                CardDivider()
                let gid = item["gameId"] as? String ?? ""
                let results = item["results"] as? [String: [String: Any]] ?? [:]
                let platforms = item["platforms"] as? [String] ?? []
                HStack(alignment: .center, spacing: 12) {
                    cover(gid)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(item["name"] as? String ?? gid).font(LauncherTheme.TypeStyle.section).lineLimit(1)
                        ForEach(platforms, id: \.self) { p in platformLine(gid, p, results[p] ?? [:]) }
                    }
                    Spacer(minLength: 12)
                    rowActions(gid, platforms, results)
                }
                .launcherRow()
            }
        }
        .launcherList()
    }

    private func platformLine(_ gid: String, _ p: String, _ r: [String: Any]) -> some View {
        let state = r["state"] as? String ?? "pending"
        let running = state == "running" && model.session?.gameID == gid
        // 安卓出好了、只是没推上手机（android_install_failed）：不当出包失败画红叉，写「已出好，没推到手机」+ 原因（两个文件在交付文件夹）
        let unsent = p == "android" && state == "failed" && r["code"] as? String == "android_install_failed"
        var text = S2ArmLauncherModel.batchPlatformName(p, language: uiLanguage) + " · " + (unsent ? t("android.unsent") : t("state." + state))
        if running, let stage = model.session?.stage, !stage.isEmpty { text += " · " + loc.backend(stage) }
        if state == "pending", r["interrupted"] as? Bool == true { text += " · " + t("interrupted") }
        if state == "failed", !unsent, let why = r["message"] as? String, !why.isEmpty { text += "：" + loc.backend(why) }
        let color: Color = unsent ? LauncherPalette.warning : state == "completed" ? LauncherPalette.ready : state == "failed" ? LauncherPalette.danger : state == "running" ? LauncherTheme.Colors.progress : .secondary
        return HStack(spacing: 6) {
            Image(systemName: unsent ? "exclamationmark.triangle.fill" : state == "completed" ? "checkmark.circle.fill" : state == "failed" ? "xmark.octagon.fill" : state == "running" ? "circle.dotted" : "circle")
                .foregroundStyle(color)
            Text(text).font(LauncherTheme.TypeStyle.caption).foregroundStyle(state == "failed" && !unsent ? LauncherPalette.danger : .secondary).lineLimit(2)
        }
    }

    @ViewBuilder private func rowActions(_ gid: String, _ platforms: [String], _ results: [String: [String: Any]]) -> some View {
        let state = { (p: String) in results[p]?["state"] as? String }
        HStack(spacing: 8) {
            if platforms.contains("android"), state("android") == "completed" || results["android"]?["code"] as? String == "android_install_failed" {
                // 交付文件夹 <库>/Android/<程序号>/（android_export）：出好的结果带 output，没推上的从库根推出
                let folder = (results["android"]?["output"] as? String).flatMap { $0.isEmpty ? nil : $0 }
                    ?? (model.provider.client.environment.library as NSString).appendingPathComponent("Android/" + gid)
                Button(BackendText.launcherText("export.done.android.reveal", language: uiLanguage)) { model.revealAndroidFiles(folder) }
                    .controllerButtonStyle(LauncherSecondaryButtonStyle()).accessibilityIdentifier("batch.android.reveal." + gid)
            }
            if platforms.contains(where: { state($0) == "failed" }) {
                if results.values.contains(where: { $0["code"] as? String == "disk_full" }) {
                    Button(t("free")) { freeSpace(gid) }.controllerButtonStyle(LauncherSecondaryButtonStyle()).disabled(model.busy).busyHint(model)
                }
                let held = model.mainBusy || model.batchHoldsPlay([gid])   // 正在玩这款：退出这局再重出
                Button(t("retry")) { model.retryBatch(gid) }.controllerButtonStyle(LauncherSecondaryButtonStyle()).disabled(held).busyHint(model, disabled: held).controllerShortcut(.rightTrigger, focused: true)
                    .accessibilityIdentifier("batch.retry." + gid)
            }
            if state("iphone") == "completed" {
                Button(BackendText.launcherText("exportsheet.open", language: uiLanguage)) { install(gid) }.controllerButtonStyle(LauncherSecondaryButtonStyle()).disabled(model.phoneQueued(gid))   // 打开导出确认页（别的作业在跑也能开，开始后排队）
            }
            if state("mac") == "completed", let game = model.games.first(where: { $0.id == gid }) {
                let blocked = !model.canPlay(gid)   // 这批还在出别的款也能玩（游戏槽）；在玩别的 / 全库动作在跑时置灰
                Button(t("play")) { model.play(game, uiLanguage: uiLanguage) }.controllerButtonStyle(LauncherSecondaryButtonStyle()).disabled(blocked).busyHint(model, disabled: blocked).controllerShortcut(.rightTrigger, focused: true)
            }
        }
    }

    private func cover(_ gid: String) -> some View {
        GameArtwork(covers: covers, cover: model.games.first(where: { $0.id == gid })?.cover)
            .frame(width: 64, height: 36).clipShape(RoundedRectangle(cornerRadius: LauncherTheme.Radius.small))
    }

    // ---- 底栏 ----

    private var actionBar: some View {
        HStack(spacing: 12) {
            if model.batchState == nil {
                let count = model.batchDraft.filter { !$0.platforms.isEmpty }.count
                let held = model.mainBusy || model.batchHoldsPlay(model.batchDraft.filter { !$0.platforms.isEmpty }.map(\.id))   // 玩别的款不挡，玩着清单里的一款挡
                Spacer()
                Button { model.startBatch() } label: {
                    Label(t("start").replacingOccurrences(of: "{0}", with: "\(count)"), systemImage: "shippingbox.fill")
                }
                .controllerButtonStyle(LauncherPrimaryButtonStyle(prominent: true)).disabled(count == 0 || held).busyHint(model, disabled: held)
                .keyboardShortcut(.defaultAction).controllerID("batch.start").controllerShortcut(.rightTrigger)
            } else {
                let s = model.batchSummary
                if model.batchRunning {
                    Spacer()
                    Button(t("cancel")) { model.stop() }.controllerButtonStyle(LauncherSecondaryButtonStyle()).accessibilityIdentifier("batch.cancel")
                } else {
                    // 暂停着（磁盘满）只给「重试」：它解除暂停、重出失败的那个平台；「继续」不解除暂停（审计 P1-164）
                    if (s["failed"] as? Int ?? 0) + (s["unsent"] as? Int ?? 0) > 0 || model.batchPaused != nil {
                        let held = model.mainBusy || model.batchHoldsPlay()
                        Button(t((s["failed"] as? Int ?? 0) == 0 && model.batchPaused == nil ? "retry" : "retry_failed")) { model.retryBatch() }.controllerButtonStyle(LauncherSecondaryButtonStyle()).disabled(held).busyHint(model, disabled: held).controllerShortcut(.rightTrigger, focused: true)
                    }
                    if model.batchPaused == nil, (s["cancelled"] as? Int ?? 0) > 0 || (s["pending"] as? Int ?? 0) > 0 {
                        let held = model.mainBusy || model.batchHoldsPlay()
                        Button(t("resume")) { model.resumeBatch() }.controllerButtonStyle(LauncherSecondaryButtonStyle()).disabled(held).busyHint(model, disabled: held)
                            .controllerID("batch.resume").controllerShortcut(.rightTrigger, focused: true)
                    }
                    Spacer()
                    Button(t("close")) { model.closeBatch() }.controllerButtonStyle(LauncherPrimaryButtonStyle(prominent: true)).accessibilityIdentifier("batch.close")
                }
            }
        }
        .padding(.horizontal, 48).padding(.vertical, 16)
        .frame(maxWidth: 960).frame(maxWidth: .infinity)
    }
}

/// 存放位置一行：登记过的位置（路径 · 剩余空间）成下拉，加一项「选择其他文件夹…」。单款和批量出包页共用
struct StorageLocationRow: View {
    @ObservedObject var model: S2ArmLauncherModel
    let language: String
    let id: String
    let selection: String
    let choose: (String) -> Void
    private static let other = "__other__"
    private func x(_ key: String) -> String { BackendText.launcherText("export.location." + key, language: language) }

    private var options: [(value: String, label: String)] {
        var rows: [(value: String, label: String)] = model.locations.map { l in
            let name = S2ArmLauncherModel.locationName(path: l.path, volume: l.volume)
            guard l.connected else { return (l.path, x("offline").replacingOccurrences(of: "{0}", with: name)) }
            guard let free = l.freeBytes else { return (l.path, name) }
            return (l.path, x("free").replacingOccurrences(of: "{0}", with: name).replacingOccurrences(of: "{1}", with: ByteCountFormatter.string(fromByteCount: free, countStyle: .file)))
        }
        if !selection.isEmpty, !rows.contains(where: { $0.value == selection }) { rows.append((selection, (selection as NSString).abbreviatingWithTildeInPath)) }
        return rows + [(Self.other, x("other"))]
    }

    var body: some View {
        VStack(alignment: .leading, spacing: LauncherTheme.Space.small) {
            HStack(spacing: 12) {
                LauncherRowIcon("externaldrive")
                Text(x("title")).font(LauncherTheme.TypeStyle.body).fixedSize()
                Spacer(minLength: 12)
                ViewThatFits(in: .horizontal) { dropdown(fill: false); dropdown(fill: true) }   // 路径太长就占满剩下的宽度、从中间省略，不挤出窗口
            }
            if let slack = model.locationSlackText(selection, language: language) {   // #444：大分配单元 / 不是 APFS
                Label(slack, systemImage: "exclamationmark.triangle").font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.warning)
                    .fixedSize(horizontal: false, vertical: true).accessibilityIdentifier(id + ".slack")
            }
        }
    }

    private func dropdown(fill: Bool) -> some View {
        LauncherDropdown(options: options, selection: selection, label: x("title"), fill: fill) { value in
            if value == Self.other { pick() } else if !value.isEmpty { choose(value) }
        }
        .truncationMode(.middle).controllerID(id).accessibilityIdentifier(id)
    }

    private func pick() {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true; panel.canChooseFiles = false; panel.canCreateDirectories = true
        panel.prompt = x("choose")
        if !selection.isEmpty { panel.directoryURL = URL(fileURLWithPath: selection, isDirectory: true) }
        if LauncherWindowPresenter.current.runPanel(panel) == .OK, let url = panel.url { choose(url.path); model.loadLocations(probe: url.path) }
    }
}

/// 推到哪台安卓手机（可选）：adb 列出的手机成下拉（androidDevices 作业），加一项「不推，只出两个文件」；没连时说不连也行。
///   批量出包、单款出包页、导出确认页、总控台共用。说明放在名称下面占满整行，不挤成右边一窄栏
struct AndroidPhoneRow: View {
    @ObservedObject var model: S2ArmLauncherModel
    let language: String
    let id: String
    var games = false   // 刷新时连已装游戏一起要（只总控台）
    var required = false   // 总控台那颗按钮要选了手机才能点：标题不写「可选」
    private func x(_ key: String) -> String { BackendText.launcherText("export." + key, language: language) }

    var body: some View {
        let phones = model.androidPhones.compactMap { d -> (value: String, label: String)? in
            guard let serial = d["serial"] as? String else { return nil }
            let name = (d["model"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? serial
            return (serial, d["state"] as? String == "device" ? name : x("android.unauthorized").replacingOccurrences(of: "{0}", with: name))
        }
        return HStack(spacing: 12) {
            LauncherRowIcon("iphone")
            VStack(alignment: .leading, spacing: 4) {
                Text(x(required ? "android.device.required" : "android.device")).font(LauncherTheme.TypeStyle.body)
                if phones.isEmpty {
                    Text(x("android.none")).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
            }
            Spacer(minLength: 12)
            if !phones.isEmpty {
                LauncherDropdown(options: phones + [("", x("android.skip"))], selection: model.androidPhone ?? "", label: x("android.device")) { model.androidPhoneChoice = $0 }
                    .controllerID(id)
            }
            Button(x("android.refresh")) { model.loadAndroidPhones(games: games) }.controllerButtonStyle(LauncherSecondaryButtonStyle()).controllerID(id + ".refresh")
        }
    }
}
