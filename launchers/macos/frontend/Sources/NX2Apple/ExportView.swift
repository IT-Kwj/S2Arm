// S2Arm（不是上游文件）：出包页（11-07 维护者：启动器围绕「出包」设计，iPhone / iPad、macOS 同为出包平台，安卓、鸿蒙留位置）。
// 自上而下：这款游戏（封面、名称、版本、本体 / 更新 / DLC，同旧启动器 ExportGameCard 的读法）→ 出包到哪些平台（带图多选卡，同上游
// TargetCard 的样子；安卓、鸿蒙置灰「计划中」；勾选记住）→ 底栏（不能出包的原因，或「开始出包 · N 个平台」）。
// 出包页没有「游戏选项」：游戏语言（11-14 维护者确认玩家可选）、主机模式、帧率、满屏等逐款选项都在启动设置，出包时不用选。
import SwiftUI
import UniformTypeIdentifiers
import NXCore
import NXModel
import NXLauncher
import S2ArmAppleAdapter

struct ExportView: View {
    @ObservedObject var model: S2ArmLauncherModel
    @EnvironmentObject var loc: Localizer
    @ObservedObject var covers: CoverCache
    /// 当前页面的选择；打开时恢复上次手动选择，没有时由模型选缺省位置。
    @State private var location = ""
    /// S 级优化卡片报了「这款什么都没有」的游戏号（整张卡不出）
    let game: GameSummary

    var body: some View {
        ExportPageLayout {
            VStack(alignment: .leading, spacing: 20) {
                ExportGameHeader(model: model, covers: covers, game: game)
                // The patch and Mod choices stay in the setup page.
                SGradeCard(model: model, gameID: game.id)
                downstream
                platformsSection
                optionsSection
            }
        } actions: {
            actionBar
        }
        .onExitCommand { model.exportFor = nil }
        // 批量出包（v0.2.4）：出包页上也能一次放进多款，识别完和这款一起列成清单、连续出包
        .onDrop(of: [.fileURL], isTargeted: nil) { providers in
            LauncherView.fileURLs(providers) { urls in model.batchSeed = game.id; model.importGames(urls, partialResults: true) }
            return true
        }
    }

    // ---- 下游深度方案（#1272）：选过之后在这里看得到选的是哪套、能改。没选过不出（导出 iPhone 时确认页会问）----
    //   「更改」弹同一个确认页（DownstreamConfirmSheet）；没有待出的单，选完只记下选择，下次导出 iPhone 按新选择走
    @ViewBuilder private var downstream: some View {
        if let offer = game.downstream, let choice = offer.choice {
            let lang = loc.lang.sharedCode
            let current = choice.isEmpty ? (offer.text(lang)?.original ?? "") : offer.name
            CardGroup(BackendText.launcherText("export.downstream.group", language: lang), footnote: BackendText.launcherText("export.downstream.note", language: lang)) {
                CardRow(current) {
                    Button(BackendText.launcherText("export.downstream.change", language: lang)) { model.downstreamPromptFor = game.id }
                        .controllerButtonStyle(LauncherSecondaryButtonStyle()).disabled(model.busy).controllerID("export.downstream.change")
                }
                .accessibilityIdentifier("export.downstream")
            }
        }
    }

    // ---- platforms ----

    private var platformsSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .firstTextBaseline) {
                Text(loc.t("s2arm.export.platforms")).launcherLabel()
                Spacer()
                if game.appleTvReady {   // 已出过 Apple TV 包：直接装到 Apple TV（tvInstall 作业）
                    Button(x("installAppleTV")) { model.installAppleTV(game) }
                        .controllerButtonStyle(LauncherSecondaryButtonStyle(size: .compact))
                        .disabled(model.busy).controllerID("export.installAppleTV")
                    Button(x("exportAppleTV")) { model.exportAppleTV(game) }   // 导出安装包（.ipa，资源在包里）：玩家用自己的签名工具签名装（11-16）
                        .controllerButtonStyle(LauncherSecondaryButtonStyle(size: .compact))
                        .disabled(model.busy).controllerID("export.exportAppleTV")
                }
            }
            ViewThatFits(in: .horizontal) {   // 窄窗口排两行，说明不挤成一长条
                tiles(ExportPlatform.allCases)
                VStack(spacing: 12) {
                    tiles(Array(ExportPlatform.allCases.prefix(3)))
                    tiles(Array(ExportPlatform.allCases.dropFirst(3)), columns: 3)
                }
            }
            .onAppear { model.loadAndroidPhones() }   // 安卓卡开不开由作业层回报（开关缺省开，S2A_ANDROID_EXPORT=0 关：关着照旧「即将推出」）
        }
    }

    private var optionsSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            locationRow
            if Self.showsAppleTVRows(targets: model.exportTargets, appleTvReady: game.appleTvReady) {
                appleTVRow
                AppleTVXcodeTeam(model: model)   // Apple TV 装机仍用 Xcode 团队（tvos.install_tv）：引导项目 / 手填团队号只在这里
            }
            if model.exportTargets.contains(.android) { androidRow }   // 出好推到哪台安卓手机（可选，adb 列出的）；不选 / 没连 = 只出两个文件
            if let error = model.choiceError {
                Text(loc.backend(error)).font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.danger).fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private func x(_ id: String) -> String { BackendText.launcherText("export." + id, language: loc.lang.sharedCode) }

    /// Apple TV 设备行和 Xcode 团队行出不出：勾了 Apple TV 要选装到哪台；没勾但这款出过 Apple TV 包（appleTvReady）时，
    /// 右上角「装到 Apple TV」按钮也用这两行选的电视和团队号，所以照出。只勾了安卓时不出（这页是出安卓包，团队号存在设置里、
    /// 设备没选时作业层只连着一台就用它，多台报出名字让玩家选，右上角按钮照样能用）
    static func showsAppleTVRows(targets: [ExportPlatform], appleTvReady: Bool) -> Bool {
        targets.contains(.tvos) || (appleTvReady && targets != [.android])
    }

    /// 推到哪台安卓手机（可选）：和批量出包、导出确认页同一行
    private var androidRow: some View {
        AndroidPhoneRow(model: model, language: loc.lang.sharedCode, id: "export.android")
            .launcherRow().launcherList()
            .onAppear { model.loadAndroidPhones() }
    }

    /// 装到哪台 Apple TV：配对过的电视列成下拉（tvDevices 作业）；一台都没有时说怎么配对，装的那一步再报真原因
    private var appleTVRow: some View {
        let options = model.appleTVs.compactMap { d -> (value: String, label: String)? in
            guard let id = d["id"] as? String else { return nil }
            let name = (d["name"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? "Apple TV"
            return (id, d["online"] as? Bool == false ? x("appleTV.offline").replacingOccurrences(of: "{0}", with: name) : name)
        }
        return HStack(spacing: 12) {
            LauncherRowIcon("appletv")
            Text(x("appleTV.device")).font(LauncherTheme.TypeStyle.body)
            Spacer(minLength: 12)
            if options.isEmpty {
                Text(x("appleTV.none")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            } else {
                LauncherDropdown(options: options, selection: model.appleTVDevice ?? "", label: x("appleTV.device")) { model.appleTVChoice = $0 }
                    .controllerID("export.appleTV")
            }
            Button(x("appleTV.refresh")) { model.loadAppleTVs() }.controllerButtonStyle(LauncherSecondaryButtonStyle()).controllerID("export.appleTV.refresh")
        }
        .launcherRow().launcherList()
        .onAppear { model.loadAppleTVs() }
    }

    /// 存放位置（游戏库结构 v3，像 Steam 的库文件夹）：这款游戏的文件夹放在哪；换了位置，出包前先整个搬过去（存档跟着走）。
    private var locationRow: some View {
        StorageLocationRow(model: model, language: loc.lang.sharedCode, id: "export.location", selection: location, choose: selectLocation)
        .launcherRow().launcherList()
        .onAppear {
            if location.isEmpty { location = model.defaultLocation(for: game) }
            model.loadLocations()
        }
        .onChange(of: model.locations) { _ in if location.isEmpty { location = model.defaultLocation(for: game) } }
        .onChange(of: model.lastLocation) { _ in if location.isEmpty { location = model.defaultLocation(for: game) } }
    }

    private func selectLocation(_ path: String) {
        location = path
        model.rememberExportLocation(path, game: game)
    }

    private func note(_ platform: ExportPlatform) -> String {
        switch platform {
        case .ios: return loc.t("s2arm.export.note.ios")
        case .tvos: return x("note.tvos")
        case .mac: return loc.t(game.playable ? "s2arm.export.note.macReady" : "s2arm.export.note.mac")
        case .android: return platform.released ? x("note.android") : loc.t("s2arm.export.soon")   // 开关后（作业层 androidDevices 回报）
        case .ohos: return loc.t("s2arm.export.soon")
        }
    }

    private func tiles(_ platforms: [ExportPlatform], columns: Int = 0) -> some View {
        HStack(alignment: .top, spacing: 12) {
            ForEach(platforms) { tile($0).frame(minWidth: 160, idealWidth: 160, maxWidth: .infinity) }
            ForEach(platforms.count..<max(columns, platforms.count), id: \.self) { _ in Color.clear.frame(maxWidth: .infinity, maxHeight: 1) }
        }
        .fixedSize(horizontal: false, vertical: true)
    }

    private func tile(_ platform: ExportPlatform) -> some View {
        let on = model.exportTargets.contains(platform)
        let open = platform.released
        return Button { model.toggleExport(platform) } label: {
            VStack(alignment: .leading, spacing: 16) {
                HStack(alignment: .center) {
                    Image(systemName: platform.symbol).font(.system(size: LauncherTheme.Metrics.statusIcon, weight: .light))
                        .foregroundStyle(on ? LauncherPalette.cream : open ? .secondary : LauncherTheme.Colors.tertiary)
                        .frame(height: 24)
                    Spacer()
                    if platform == .android && open {   // 安卓开放后标 Beta（12-04 维护者：还在完善、建议开发者测试用）；各语言都写「Beta」；放在勾选框旁边，平台名不被挤断行
                        LauncherBadge("BETA", foreground: LauncherTheme.Colors.secondary, background: .clear, border: LauncherTheme.Colors.borderStrong,
                                      font: LauncherTheme.TypeStyle.micro, tracking: 1, horizontalPadding: 5, height: 16)
                    }
                    if open {
                        LauncherCheckmark(on, size: 18)
                    } else {
                        Image(systemName: "lock").font(.system(size: LauncherTheme.IconSize.small, weight: .semibold)).foregroundStyle(LauncherTheme.Colors.tertiary)
                    }
                }
                VStack(alignment: .leading, spacing: 4) {
                    Text(platform.title(loc)).font(LauncherTheme.TypeStyle.card).lineLimit(1).foregroundStyle(open ? LauncherTheme.Colors.text : LauncherTheme.Colors.tertiary)
                    Text(note(platform)).font(LauncherTheme.TypeStyle.caption).foregroundStyle(open ? LauncherTheme.Colors.secondary : LauncherTheme.Colors.tertiary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                Spacer(minLength: 0)
            }
            .padding(16).frame(maxWidth: .infinity, minHeight: 126, maxHeight: .infinity, alignment: .topLeading)
            .launcherTile(selected: on, interactive: open)
        }
        .controllerButtonStyle(.plain).controllerRingRadius(LauncherTheme.Metrics.cardRadius)
        .controllerID("export.platform." + platform.rawValue)
        .disabled(!open || model.mainBusy)
        .busyHint(model, disabled: open)
        .accessibilityLabel(platform.title(loc))
        .accessibilityValue(open ? loc.t(on ? "s2arm.export.checked" : "s2arm.export.unchecked") : loc.t("s2arm.export.soon"))
        .accessibilityAddTraits(on ? .isSelected : [])
        .accessibilityIdentifier("export.platform." + platform.rawValue)
    }

    // ---- action bar ----

    private func reason(_ blocker: ExportBlocker) -> String {
        switch blocker {
        case .noPlatform: return loc.t("s2arm.export.block.noPlatform")
        case .game(let text): return loc.backend(text)
        case .keys: return loc.t("s2arm.export.block.keys")
        case .busy: return loc.t("s2arm.export.block.busy")
        case .alreadyQueued: return loc.t("s2arm.export.block.alreadyQueued")
        }
    }

    private var actionBar: some View {
        let blocker = model.exportBlocker(game)
        return HStack(spacing: 12) {
            if let blocker {
                Label(reason(blocker), systemImage: "info.circle").font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("export.reason")
                if blocker == .keys {
                    Button(x("fix.keys")) { model.showKeys = true }.controllerButtonStyle(LauncherSecondaryButtonStyle())
                }
                if case .game = blocker, !game.missing.isEmpty {
                    Button(x("fix.readd")) { model.showAddGames = true }.controllerButtonStyle(LauncherSecondaryButtonStyle())
                }
            } else {
                Text(loc.t("s2arm.export.hint")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            Spacer(minLength: 12)
            Button(loc.t("s2arm.job.cancel")) { model.exportFor = nil }
                .controllerButtonStyle(LauncherSecondaryButtonStyle(prominent: true))
                .keyboardShortcut(.cancelAction).controllerID("export.cancel").controllerShortcut(.back)
            // 出 iPhone 包只出包（0.6.4 维护者：推到设备 / 导出只走游戏详情区的「导出…」确认页，出包页不再有 iPhone 的「出完之后」）
            Button { _ = model.export(game, location: location.isEmpty ? nil : location) } label: {
                Text(model.mainBusy || model.phoneHolds(game.id) ? x("action.queue") : startTitle)
            }
            .controllerButtonStyle(LauncherPrimaryButtonStyle(prominent: true))
            .disabled(blocker?.stopsStart == true)   // 缺文件 / 缺 keys 只在左边提示，不置灰（作业层核实）
            .busyHint(model, disabled: blocker == .busy)   // 别的任务（非出包）在跑：说在等谁（出包在跑时这里是「排队」，不置灰）
            .keyboardShortcut(.defaultAction)
            .controllerID("export.start").controllerShortcut(.rightTrigger)
            .padTarget("export.start", scope: "main", radius: LauncherTheme.Metrics.controlRadius) { _ = model.export(game, location: location.isEmpty ? nil : location) }
            .accessibilityLabel(startTitle)
            .accessibilityIdentifier("export.start")
        }
    }
}

extension ExportView {
    /// 开始按钮：一个平台「开始出包」，几个平台「开始出包 · N 个平台」
    var startTitle: String {
        let count = model.exportTargets.count
        return count > 1 ? String(format: loc.t("s2arm.export.startCount"), count) : loc.t("s2arm.export.start")
    }
}

extension ExportPlatform {
    /// 平台卡上的名字：Apple TV 的文案在共享体验表（export.platform.tvos），其余照旧在前端表
    func title(_ loc: Localizer) -> String {
        self == .tvos ? BackendText.launcherText("export.platform.tvos", language: loc.lang.sharedCode) : loc.t("s2arm.export.platform." + rawValue)
    }

    /// 平台卡上的图（同旧启动器 BuildPlatform.symbol）。
    var symbol: String {
        switch self {
        case .ios: return "iphone"
        case .tvos: return "appletv"
        case .mac: return "laptopcomputer"
        case .android: return "apps.iphone"
        case .ohos: return "square.stack.3d.up"
        }
    }
}
