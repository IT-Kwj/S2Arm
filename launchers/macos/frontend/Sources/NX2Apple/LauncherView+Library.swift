// Derived from NX2Apple LauncherView+Library.swift (908e4e84, MIT; see ../../UPSTREAM.md).
// S2Arm: the Home layout lives in LauncherView+Home; this file keeps library status,
// management actions and file drops shared with that layout.
import AppKit
import Darwin
import SwiftUI
import UniformTypeIdentifiers
import NXCore
import NXModel
import NXLauncher
import S2ArmAppleAdapter

extension LauncherView {
    var libraryPage: some View {
        GeometryReader { geometry in
            if model.games.isEmpty && !model.libraryLoaded {
                loadingLibrary
            } else if model.showsWelcome {
                emptyLibrary
            } else {
                homeLibrary(size: geometry.size)
            }
        }
    }

    /// 第一次读游戏库还没回来：只显示「正在读取」，不先闪「还没有游戏」（11-07 界面验收）。
    var loadingLibrary: some View {
        VStack(spacing: 16) {
            LauncherSpinner(size: 32)
            Text(loc.t("s2arm.library.loading")).font(LauncherTheme.TypeStyle.body).foregroundStyle(.secondary)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    /// 游戏库还是空的：欢迎页兼环境检查（11-08 维护者），有游戏后回到游戏库。
    var emptyLibrary: some View {
        WelcomeView(model: model)
    }

    func cardTargeted(_ id: String) -> Binding<Bool> {
        Binding(get: { dropCard == id }, set: { dropCard = $0 ? id : (dropCard == id ? nil : dropCard) })
    }
    static let gameFileTypes: Set<String> = ["nsp", "xci", "nsz", "xcz", "nup"]   // 同后端 pack/jobs/library.py SOURCE_SUFFIXES（#611：漏了 Switch 2 的 .nup，拖到卡片上会被当成存档）
    func dropOnCard(_ urls: [URL], game: GameSummary) {
        guard let first = urls.first else { return }
        let ext = first.pathExtension.lowercased()
        if urls.count == 1, ext == "keys" { model.importKeys(first); return }
        if urls.contains(where: { Self.gameFileTypes.contains($0.pathExtension.lowercased()) }) { model.importGames(urls, partialResults: true); return }
        saveDrop = first; saveFor = game.id
    }

    /// 显示的是上次的列表（刷新失败）：标明是上次的、说原因、给重试。后台正常刷新时只在顶栏转轻菊花，避免首屏横幅占位导致封面排下移再上跳。
    @ViewBuilder var staleToast: some View {
        if model.showingSnapshot && !model.games.isEmpty && model.libraryError != nil {
            HStack(spacing: 12) {
                ToastIcon("exclamationmark.arrow.triangle.2.circlepath", LauncherPalette.danger)
                Text(txt("library.stale.failed").replacingOccurrences(of: "{0}", with: loc.backend(model.staleLibraryError ?? ""))).font(LauncherTheme.TypeStyle.section)
                    .fixedSize(horizontal: false, vertical: true)
                Spacer(minLength: 12)
                Button(txt("library.stale.retry")) { model.refresh() }.controllerButtonStyle(LauncherSecondaryButtonStyle()).accessibilityIdentifier("library.stale.retry")
                if model.libraryOffline {   // 游戏库离线：直接打开选库面板（同设置里「选择游戏库」），选了就换库、照常读新库
                    Button(txt("library.stale.chooseFolder")) { if let url = LibraryPanel.choose(loc) { model.changeLibrary(to: url) } }
                        .controllerButtonStyle(LauncherSecondaryButtonStyle()).accessibilityIdentifier("library.stale.chooseFolder")
                }
            }
            .toastCard(LauncherPalette.danger, fill: 0.10, border: 0.5)
        }
    }

    func moreMenu(_ game: GameSummary) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            VStack(alignment: .leading, spacing: 6) {
                Text(txt("library.sizes.title")).font(LauncherTheme.TypeStyle.captionStrong).foregroundStyle(.secondary)
                GameSizesList(sizes: game.sizes)
            }
            .padding(.horizontal, 12).padding(.vertical, 6)
            Divider().opacity(0.3).padding(.vertical, 4)
            if model.finishedExports[game.id] != nil, !(model.mainBusy && model.session?.gameID == game.id) {   // 这款上次出包 / 装机 / 导出的结果页（原首页圆钮）
                moreRow(txt("library.hero.results"), "checkmark.seal") { model.viewingResult = model.finishedExports[game.id] }
            }
            if game.playable || game.iphoneReady {   // 出包页（其它平台 / 重新出包）：首页那颗胶囊收进这里
                moreRow(loc.t("s2arm.export.action"), "shippingbox") { model.exportFor = game.id }
            }
            if game.appleTvReady {   // #1429：出好 Apple TV 包的款，游戏库里也有「装到 Apple TV」（原先只在出包页 / 出包结果页，离开就找不到）
                moreRow(BackendText.launcherText("export.installAppleTV", language: loc.lang.sharedCode), "appletv") { model.installAppleTV(game) }
                    .disabled(model.busy)
            }
            moreRow(loc.t("s2arm.action.freeSpace"), "externaldrive") { spaceFor = game.id }
            moreRow(txt("game.display"), "slider.horizontal.3") { displayFor = game.id }
            moreRow(txt("game.saves"), "tray.full") { saveFor = game.id }
            moreRow(txt("game.input"), "gamecontroller") { inputFor = game.id }
            moreRow(txt("game.diag"), "paperplane") { model.diagUploadFor = game.id }   // 上传给开发者；上传没成在弹窗里退回导出
            if !game.location.path.isEmpty {
                moreRow(txt("library.menu.reveal"), "folder") { model.reveal(game) }
            }
            Divider().opacity(0.3).padding(.vertical, 4)
            moreRow(txt("game.delete"), "trash", danger: true) { deleteFor = game }
        }
        .padding(8).frame(width: 220).font(LauncherTheme.TypeStyle.section).preferredColorScheme(.dark)
        .controllerBackAction("home.more.close") { moreFor = nil }
    }

    private func moreRow(_ title: String, _ symbol: String, danger: Bool = false, action: @escaping () -> Void) -> some View {
        let activate = { moreFor = nil; action() }
        return Button(action: activate) {
            MoreMenuRowLabel(title: title, symbol: symbol, danger: danger)
        }
        .buttonStyle(.plain)
        .controllerControl(activate: activate)
        .controllerRingRadius(LauncherTheme.Focus.rowRadius)
    }

    /// 游戏卡片右键菜单：项和灰的说明行都来自 model.cardMenuRows（0.7.3，离屏核对图 CardMenuPreview 用同一份），这里只接动作
    @ViewBuilder func cardMenu(_ game: GameSummary) -> some View {
        ForEach(model.cardMenuRows(game)) { row in
            switch row.kind {
            case .item(let enabled, let danger):
                Button(role: danger ? .destructive : nil) { cardMenuAction(row.id, game) } label: { Label(cardMenuText(row.title), systemImage: row.symbol) }
                    .disabled(!enabled)
            case .note:
                Text(cardMenuText(row.title))   // 不可点的一行：上面几项为什么灰
            case .divider:
                Divider()
            }
        }
    }

    private func cardMenuText(_ title: CardMenuRow.Title) -> String {
        switch title {
        case .mac(let key): return loc.t(key)
        case .shared(let key): return txt(key)
        case .busy: return model.busyHint(loc) ?? ""
        }
    }

    private func cardMenuAction(_ id: String, _ game: GameSummary) {
        switch id {
        case "play": model.play(game, uiLanguage: uiLanguage)
        case "export": model.exportFor = game.id
        case "launchSettings": displayFor = game.id
        case "reveal": model.reveal(game)
        case "move": moveGame(game)
        case "clearCache": model.clearCache(game)
        case "delete": deleteFor = game
        default: break
        }
    }

    func moveGame(_ game: GameSummary) {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true; panel.canChooseFiles = false; panel.canCreateDirectories = true
        panel.prompt = BackendText.launcherText("export.location.choose", language: uiLanguage)
        if LauncherWindowPresenter.current.runPanel(panel) == .OK, let url = panel.url { model.moveGame(game, to: url) }
    }

    func relinkGame(_ game: GameSummary) {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true; panel.canChooseFiles = false
        panel.message = txt("library.missing.pick")
        if LauncherWindowPresenter.current.runPanel(panel) == .OK, let url = panel.url { model.relinkGame(game, folder: url) }
    }

    /// 卡片和大图上的可用状态。设备签名的到期时间在设备操作区显示。
    func statusLine(_ game: GameSummary) -> (text: String, color: Color) {
        if model.playHolds(game.id) { return (loc.t("s2arm.library.running"), LauncherTheme.Colors.progress) }   // 「运行中」按游戏槽判
        if model.queuedDeletes[game.id] != nil { return (loc.t("s2arm.notice.delete.queued"), LauncherTheme.Colors.progress) }   // 出包时点了删：等出完就删
        if model.mainJobs.contains(where: { $0.gameID == game.id }) { return (loc.t("s2arm.job.running"), LauncherTheme.Colors.progress) }   // 主槽或按款作业槽在动它
        if model.exportQueue.contains(where: { $0.game.id == game.id }) { return (txt("export.status.queued"), LauncherTheme.Colors.progress) }
        // 存放位置（游戏库结构 v3）：移动硬盘没插 → 灰色「未连接」，插回来自动恢复；文件夹没了 → 红字，点卡片重新指定或移除
        // 未连接给具体路径（同出包页下拉框）：卷名会重名（内置盘一律「系统盘」），看不出是哪个位置没连上
        if game.location.state == "offline" {
            let place = game.location.path.isEmpty ? game.location.volume : (game.location.path as NSString).abbreviatingWithTildeInPath
            return (txt("library.location.offline").replacingOccurrences(of: "{0}", with: place), LauncherPalette.unbuilt)
        }
        if game.location.state == "missing" { return (txt("library.location.missing"), LauncherPalette.danger) }
        var parts: [String] = []
        // 正在显示专门的签名状态时，那里已经写明推到了哪种设备。
        if game.iphoneInstalledAt != nil, model.freeSignDaysLeft(game) == nil {
            parts.append(txt("library.status.installedPaid").replacingOccurrences(of: "{0}", with: BackendText.deviceKind(game.iphoneInstallKind)))
        } else if game.iphoneReady, game.iphoneInstalledAt == nil {
            parts.append(txt("library.status.iphone"))
        }
        if game.playable { parts.append(loc.t("library.ready")) }
        if parts.isEmpty {
            if game.iphoneReady { return (txt("library.status.iphone"), LauncherPalette.ready) }
            return (loc.t("s2arm.library.notPrepared"), LauncherPalette.unbuilt)
        }
        return (parts.joined(separator: " · "), LauncherPalette.ready)
    }

    func status(_ game: GameSummary, prominent: Bool = false) -> some View {
        let (text, color) = statusLine(game)
        return VStack(alignment: .leading, spacing: 4) {
        HStack(spacing: 8) {
            Circle().fill(color).frame(width: prominent ? 9 : 7, height: prominent ? 9 : 7)
            Text(prominent ? text.uppercased() : text)
                .font(prominent ? LauncherTheme.TypeStyle.captionStrong : LauncherTheme.TypeStyle.detail)
                .tracking(prominent ? 1.3 : 0)
                .foregroundStyle(color)
            if !game.display.isEmpty {
                Text("· " + game.display).font(prominent ? LauncherTheme.TypeStyle.detail : LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).lineLimit(1)
            }
        }
        // 导入时数据校验不过、照常导入的款（11-17）：选中时黄字说一句（卡片角标只有图标，手柄玩家看不到悬停说明）
        if game.integritySkipped {
            Label(loc.backend(LauncherView.integritySkippedNote), systemImage: "exclamationmark.triangle.fill")
                .font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.warning).fixedSize(horizontal: false, vertical: true)
        }
        // S 级优化升级没做完（上次中途退出了启动器）：一行说明，点了打开「S 级优化升级」页接着升（11-18 维护者）
        if game.sgradeIncomplete && !model.sgradeUpgrading(game.id) {
            Button { model.sgradeUpgradeOpen = true } label: {
                Label(txt("sgrade.upgrade.incomplete"), systemImage: "exclamationmark.arrow.circlepath")
                    .font(LauncherTheme.TypeStyle.caption).foregroundStyle(SGradeCardView.gold).fixedSize(horizontal: false, vertical: true)
            }
            .controllerButtonStyle(.plain).controllerID("sgrade.incomplete." + game.id)
        }
        }
        .accessibilityElement(children: .contain)
    }
}

/// A cover filling its frame (upstream ArtworkFill without the focus point: S2Arm covers have none).
struct CoverFill: View {
    let image: NSImage
    var body: some View {
        // 填满后溢出的部分 .clipped() 只裁显示、不裁点击区域：不限定的话，接近正方形的封面会把点击区域伸出框外，
        //   盖住上面的「返回游戏库」、旁边的卡片（11-09 维护者：丝之歌出包页返回点不了；AX 量到封面按钮高 236、看得见的只有 131）。
        //   用 Color.clear.overlay 代替 GeometryReader，避免卡片从小变大时 GeometryReader 尺寸一步到位跳过插值动画
        Color.clear
            .overlay {
                Image(nsImage: image).resizable().interpolation(.high).scaledToFill()
            }
            .clipped()
            .contentShape(Rectangle())
    }
}

/// Artwork I/O runs off the UI thread. A slow volume must not block selection or window layout.
/// Cache by path + target modification time; retry missing/invalid artwork when its file changes.
@MainActor final class CoverCache: ObservableObject {
    struct Loaded {
        let version: String
        let image: NSImage?
        var decoded = false
    }
    typealias Loader = (String, String?) -> Loaded
    private var images: [String: NSImage] = [:]
    private var versions: [String: String] = [:]
    private var pending: Set<String> = []
    private let loader: Loader
    @Published private var revision = 0

    init(loader: @escaping Loader = CoverCache.load) { self.loader = loader }

    func image(_ path: String?) -> NSImage? {
        guard let path else { return nil }
        if pending.insert(path).inserted {
            let previous = versions[path], loader = loader
            DispatchQueue.global(qos: .userInitiated).async { [weak self] in
                let result = loader(path, previous)
                DispatchQueue.main.async {
                    guard let self else { return }
                    self.pending.remove(path)
                    guard self.versions[path] != result.version else { return }
                    self.versions[path] = result.version
                    self.images[path] = result.image
                    if result.decoded { LauncherWork.count(.artworkDecode) }
                    self.revision &+= 1
                }
            }
        }
        return images[path]
    }

    nonisolated private static func load(_ path: String, _ previous: String?) -> Loaded {
        // Only the target timestamp is needed, not Foundation's extra extended-attribute queries.
        var metadata = stat()
        guard path.withCString({ fstatat(AT_FDCWD, $0, &metadata, 0) }) == 0 else { return Loaded(version: "", image: nil) }
        let version = String(metadata.st_mtimespec.tv_sec) + "." + String(metadata.st_mtimespec.tv_nsec)
        guard version != previous else { return Loaded(version: version, image: nil) }
        // Read the bytes here: NSImage(contentsOfFile:) can defer file access until main-thread drawing.
        let image = (try? Data(contentsOf: URL(fileURLWithPath: path))).flatMap(NSImage.init(data:))
        _ = image?.representations
        return Loaded(version: version, image: image, decoded: true)
    }
}

/// 游戏卡片的拖放落点：拖着文件经过时封面描虚线，放下交给 perform（LauncherView.dropOnCard）。
struct CardDrop: ViewModifier {
    let targeted: Binding<Bool>
    let artwork: CGFloat
    let perform: ([URL]) -> Void
    func body(content: Content) -> some View {
        content
            .overlay(alignment: .top) {
                if targeted.wrappedValue {
                    RoundedRectangle(cornerRadius: LauncherTheme.Radius.large).strokeBorder(LauncherPalette.cream, style: StrokeStyle(lineWidth: 2, dash: [6, 4]))
                        .frame(height: artwork).allowsHitTesting(false)
                }
            }
            .onDrop(of: [UTType.fileURL], isTargeted: targeted) { providers in
                LauncherView.fileURLs(providers, perform)
                return true
            }
    }
}

private struct MoreMenuRowLabel: View {
    let title: String
    let symbol: String
    let danger: Bool
    @State private var hovered = false

    var body: some View {
        // 图标放固定宽度的框里、和文字按中线对齐：Label 的图标宽度跟着符号走，各行文字起点会错开（11-09 维护者截图）
        HStack(alignment: .center, spacing: 8) {
            Image(systemName: symbol).font(.system(size: LauncherTheme.IconSize.button, weight: .medium)).frame(width: 20, height: 20, alignment: .center)
            Text(title).lineLimit(1)
        }
        .frame(maxWidth: .infinity, alignment: .leading).padding(.horizontal, 12).padding(.vertical, 8)
        .background(hovered ? LauncherTheme.Colors.hover : .clear, in: RoundedRectangle(cornerRadius: LauncherTheme.Radius.small))
        .contentShape(Rectangle())
        .foregroundStyle(danger ? LauncherPalette.danger : Color.primary)
        .onHover { hovered = $0 }
    }
}

/// 详情区「更新」按钮（0.6.4）：没做过 iPhone 版不出；做过、没有原因 → 灰色不可点「无需更新」；有原因 → 主色「更新这款」。
///   点了不二次确认、按钮当场变进度（不只标题栏）；同款正在出包 / 推送 / 在玩时置灰（作业层同一款不并行做）
struct HeroUpdateButton: View {
    @ObservedObject var model: S2ArmLauncherModel
    @EnvironmentObject var loc: Localizer
    let game: GameSummary
    private func txt(_ id: String) -> String { BackendText.launcherText(id, language: loc.lang.sharedCode) }

    @ViewBuilder var body: some View {
        let state = model.updateButton(game)
        let run = model.gameUpdate(game)
        if state != .hidden {
            if let run, run.running {
                let p = run.progress.overall ?? run.progress.fraction
                Button {} label: {
                    Label(txt("update.hint.running") + (p.map { " \(Int(($0 * 100).rounded(.down)))%" } ?? ""), systemImage: "arrow.triangle.2.circlepath")
                }
                .controllerButtonStyle(ConsolePillButtonStyle()).disabled(true)
                .overlay(alignment: .bottom) { SGradeUpgradeBar(progress: p).padding(.horizontal, 24).padding(.bottom, 6) }
                .controllerID("hero.update").accessibilityIdentifier("hero.update.running")
            } else if model.rebuildInsteadOfUpdate(game) {   // 更新弄不完、只有整款重出有用：同一个位置换成「重新出包」，不并排放两颗
                Button { model.repackWholeGame(game) } label: { HeroFitLabel(title: txt("update.repackButton"), symbol: "shippingbox") }
                    .controllerButtonStyle(ConsolePillButtonStyle()).updateDot().layoutPriority(1).accessibilityLabel(txt("update.repackButton"))
                    .disabled(model.entryBlockKey(game) != nil)
                    .blockHint(model.entryBlockKey(game).map(txt))
                    .controllerID("hero.update").accessibilityIdentifier("update.repackButton." + game.id)
            } else if case .update = state {
                // 0.7.3：窄窗 / 长译文放不下整句收成图标（同「导出…」），不截成半句；让位优先于「导出…」（layoutPriority 1）
                Button { model.updateGame(game) } label: { HeroFitLabel(title: txt("update.hint.button.short"), symbol: "arrow.triangle.2.circlepath") }
                    .controllerButtonStyle(ConsolePillButtonStyle()).updateDot().layoutPriority(1).accessibilityLabel(txt("update.hint.button"))
                    .disabled(model.entryBlockKey(game) != nil)
                    .blockHint(model.entryBlockKey(game).map(txt))   // 0.7.3：灰时悬停说为什么（在玩 / 在出这款 / 在推这款）
                    .controllerID("hero.update").accessibilityIdentifier("hero.update")
                    .launcherTooltip(txt("update.hint.button") + "\n" + txt("update.hint.button.help"), placement: .above)   // 按钮上是短名 / 图标，悬停先说全名
            } else {
                Button {} label: { HeroFitLabel(title: txt("update.hint.upToDate"), symbol: "checkmark.circle") }
                    .controllerButtonStyle(ConsolePillButtonStyle()).layoutPriority(1).disabled(true)
                    .modifier(HeroIconTooltip(title: txt("update.hint.upToDate"))).accessibilityLabel(txt("update.hint.upToDate"))
                    .controllerID("hero.update").accessibilityIdentifier("hero.update.upToDate")
            }
        }
    }

}

/// 按钮下的几行：橙色 = 为什么建议更新（对不上几样写几行）；黄色 = 刚做完的这次没做齐的几项（作业层 update_incomplete 原句）；红色 = 没做成的原因
struct HeroUpdateLines: View {
    @ObservedObject var model: S2ArmLauncherModel
    @EnvironmentObject var loc: Localizer
    let game: GameSummary
    private func txt(_ id: String) -> String { BackendText.launcherText(id, language: loc.lang.sharedCode) }

    /// 选这款的原件（同添加游戏收的格式；文件夹 = 解包好的游戏）
    private func pickSource() {
        let panel = NSOpenPanel()
        panel.message = txt("update.relink.pick")
        panel.canChooseFiles = true; panel.canChooseDirectories = true; panel.allowsMultipleSelection = false
        if LauncherWindowPresenter.current.runPanel(panel) == .OK, let url = panel.url { model.relinkSource(game, source: url) }
    }

    /// 不更新手机上就打不开的那一条
    private static let breaking = "update.hint.reason.hostAbi"

    @ViewBuilder var body: some View {
        let reasons = model.updateReasons(game).compactMap(S2ArmLauncherModel.updateReasonKey).reduce(into: [String]()) { if !$0.contains($1) { $0.append($1) } }   // libGen / shaderMiss 同着色器那句：只写一次
        let run = model.gameUpdate(game)
        let failure = run.flatMap { $0.running ? nil : $0.failure }
        // 更新只改电脑上这份：这款装到过设备的，做完说一句手机上那份要再导一次（不然玩家以为手机上已经是新的）
        let sendAgain = run.map { !$0.running && $0.failure == nil } == true && game.iphoneInstalledAt != nil
        // #1961：要整款重新出包（宿主约定号变了、上一次更新回的就是要重出、或刚找回原件）→ 上面那颗换成「重新出包」，这里写一句原因，玩家点了才排
        let repackNote = model.rebuildInsteadOfUpdate(game) && run?.running != true
        let incomplete = model.updateIncompleteLines(game)
        if game.iphoneReady, !reasons.isEmpty || !incomplete.isEmpty || failure != nil || sendAgain || repackNote || run?.running == true {
            VStack(alignment: .leading, spacing: LauncherTheme.Space.small) {
                // 正在更新：当前这一段的计数、速度、还剩多久（重编着色器库一段可能几小时，只看整单百分比分不出卡没卡；11-21）
                if let run, run.running, run.progress.total != nil {
                    let p = run.progress
                    TimelineView(.periodic(from: .now, by: 1)) { timeline in
                        let count = p.countText.isEmpty ? nil : p.countText + (p.unit == "MB" ? " MB" : "")
                        let parts = [p.stage.isEmpty ? nil : loc.backend(p.stage), count, p.rateText.isEmpty ? nil : p.rateText, p.clock(at: timeline.date, left: loc.t("prog.eta"))]
                        Text(parts.compactMap { $0 }.filter { !$0.isEmpty }.joined(separator: " · "))
                            .font(LauncherTheme.TypeStyle.caption).monospacedDigit().foregroundStyle(LauncherTheme.Colors.text).lineLimit(1)
                    }
                    .accessibilityIdentifier("update.progress." + game.id)
                }
                if !repackNote { ForEach(reasons.sorted { $0 == Self.breaking && $1 != Self.breaking }, id: \.self) { key in   // 不更新就打不开的排最前、用橙色警示；改进类的只是说明
                    let breaking = key == Self.breaking
                    Label(LauncherCopy.note(txt(key)), systemImage: breaking ? "exclamationmark.triangle.fill" : "arrow.triangle.2.circlepath")
                        .font(LauncherTheme.TypeStyle.caption).foregroundStyle(breaking ? AnyShapeStyle(LauncherPalette.warning) : AnyShapeStyle(LauncherTheme.Colors.secondary)).fixedSize(horizontal: false, vertical: true)
                } }   // 要整款重出时只写下面那一句：重出一次，这几样都一起解决
                ForEach(incomplete, id: \.self) { line in
                    Label(LauncherCopy.note(loc.backend(line)), systemImage: "exclamationmark.triangle.fill")
                        .font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.warning).fixedSize(horizontal: false, vertical: true)
                }
                if let run, !run.running, run.relinked {
                    Label(LauncherCopy.note(txt("update.relink.done")), systemImage: "checkmark.circle")
                        .font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
                // #1961：建议重新出包（不自动排）：按真实原因说清为什么（repackNoteKey）、时间较长；玩家点「重新出包」才排进整款重出（repackWholeGame）
                if repackNote {
                    let key = model.repackNoteKey(game), must = key.hasSuffix("hostAbi")   // 不重出手机上就打不开的才用橙色
                    Label(LauncherCopy.note(txt(key)), systemImage: must ? "exclamationmark.triangle.fill" : "info.circle")
                        .font(LauncherTheme.TypeStyle.caption).foregroundStyle(must ? AnyShapeStyle(LauncherPalette.warning) : AnyShapeStyle(LauncherTheme.Colors.secondary)).fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("update.repackNote." + game.id)
                }
                // #1961：原料和原件都不在 → 就在黄字下补原件（选错了作业层拒、不改记录）；找回后给建议重新出包，不自动排
                if let run, !run.running, run.relinkSource {
                    Button(txt(run.relinking ? "update.relink.checking" : "update.relink")) { pickSource() }
                        .controllerButtonStyle(LauncherSecondaryButtonStyle(capsule: true)).disabled(run.relinking).padding(.top, LauncherTheme.Space.xSmall)
                        .accessibilityIdentifier("update.relink." + game.id)
                }
                if sendAgain {
                    Label(LauncherCopy.note(txt("update.hint.sendAgain")), systemImage: "iphone.and.arrow.forward")
                        .font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
                if let failure {
                    Text(txt("update.hint.failed").replacingOccurrences(of: "{0}", with: loc.backend(failure)))
                        .font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.danger).fixedSize(horizontal: false, vertical: true)
                }
            }
            .labelStyle(LauncherLabelStyle(iconSize: LauncherTheme.IconSize.small))
            .launcherArtShadow()
            .accessibilityElement(children: .contain).accessibilityIdentifier("update.lines." + game.id)
        }
    }
}

/// 整句放得下就带字，放不下（窄窗、法语这类长译文）只留图标，不截成半句（同游戏卡「导出…」fitLabel；说明在悬停 / 读屏里）
/// 这一排只有最前面的主按钮用奶油底；要更新的款在按钮右上角点一个橙点（updateDot），不再多一颗奶油色按钮抢主次
struct HeroFitLabel: View {
    let title: String
    var symbol: String?   // nil = 安卓机器人（系统图标里没有）
    var body: some View {
        ViewThatFits(in: .horizontal) {
            Label { Text(title) } icon: { icon }.lineLimit(1).fixedSize()
            icon.heroIconOnly()
        }
    }

    private var icon: some View {
        Group {
            if let symbol { Image(systemName: symbol) } else { AndroidGlyph() }
        }
    }
}

extension View {
    /// 收成图标时和旁边的圆钮同宽：胶囊两边各有留白，凑满一个正圆
    func heroIconOnly() -> some View {
        let spec = LauncherTheme.buttonSpec(.hero)
        return frame(width: spec.height - spec.horizontalPadding * 2).preference(key: HeroIconOnly.self, value: true)
    }
}

private struct HeroIconOnly: PreferenceKey {
    static let defaultValue = false
    static func reduce(value: inout Bool, nextValue: () -> Bool) { value = value || nextValue() }
}

/// 悬停提示只在按钮收成图标时出名称：字都在按钮上时再说一遍是多余的
struct HeroIconTooltip: ViewModifier {
    let title: String
    @State private var iconOnly = false
    func body(content: Content) -> some View {
        content.onPreferenceChange(HeroIconOnly.self) { iconOnly = $0 }
            .launcherTooltip(iconOnly ? title : "", placement: .above)
    }
}

private extension View {
    /// 「有更新」橙点：压在胶囊右上角的圆弧上，按钮带字 / 只剩图标时位置都一样
    func updateDot() -> some View {
        overlay(alignment: .topTrailing) {
            Circle().fill(LauncherPalette.warning).frame(width: 9, height: 9)
                .padding(2).background(LauncherTheme.Colors.scrim, in: Circle())
                .offset(x: -1, y: 1).allowsHitTesting(false).accessibilityHidden(true)
        }
    }
}

/// 安卓机器人的头：半圆 + 两根天线，眼睛镂空；颜色跟着按钮文字
struct AndroidGlyph: View {
    var body: some View {
        ZStack {
            Path { p in
                p.move(to: CGPoint(x: 1, y: 14))
                p.addArc(center: CGPoint(x: 11, y: 14), radius: 10, startAngle: .degrees(180), endAngle: .degrees(0), clockwise: false)
                p.closeSubpath()
                for x in [6.6, 15.4] { p.addEllipse(in: CGRect(x: x - 1.15, y: 8.6, width: 2.3, height: 2.3)) }
            }.fill(style: FillStyle(eoFill: true))
            Path { p in
                for side in [-1.0, 1.0] {
                    p.move(to: CGPoint(x: 11 + side * 5, y: 5.6)); p.addLine(to: CGPoint(x: 11 + side * 7.2, y: 1.6))
                }
            }.stroke(style: StrokeStyle(lineWidth: 1.5, lineCap: .round))
        }
        .frame(width: 19, height: 12)
    }
}

/// 详情区安卓那一格（0.7.3，androidEntry）：和「导出…」同一排、固定一个位置，出过包前后只换文字和状态、不跳行；放不下只留安卓图标——
///   没出过 → 「出安卓包」；出过、catalog android.update 有项 → 「安卓（Beta）」带橙点 + 下面橙色原因；空 → 灰「安卓（Beta）」；整句（更新这款 / 无需更新 · 安卓）在悬停和读屏里；
///   安卓出包关着 → 不出。点了都走 exportAndroid（点下时现读手机列表，连着唯一一台就接着推）；同款被占着时置灰，悬停说原因（entryBlockKey）
struct HeroAndroidButton: View {
    @ObservedObject var model: S2ArmLauncherModel
    @EnvironmentObject var loc: Localizer
    let game: GameSummary
    private func txt(_ id: String) -> String { BackendText.launcherText(id, language: loc.lang.sharedCode) }

    @ViewBuilder var body: some View {
        let android = txt("batch.android")
        let block = model.entryBlockKey(game, queue: true, androidCheck: true)
        switch model.androidEntry(game) {
        case .firstPack:
            Button { Task { await model.exportAndroid(game.id) } } label: { HeroFitLabel(title: txt("exportgame.android.start")) }
                .controllerButtonStyle(ConsolePillButtonStyle())
                .disabled(block != nil).blockHint(block.map(txt)).modifier(HeroIconTooltip(title: txt("exportgame.android.start"))).accessibilityLabel(txt("exportgame.android.start"))
                .controllerID("hero.android").accessibilityIdentifier("hero.androidFirstPack")
        case .update:
            Button { Task { await model.exportAndroid(game.id) } } label: { HeroFitLabel(title: android) }
                .controllerButtonStyle(ConsolePillButtonStyle()).updateDot()
                .disabled(block != nil).blockHint(block.map(txt)).launcherTooltip(txt("update.hint.button") + " · " + android, placement: .above).accessibilityLabel(txt("update.hint.button") + " · " + android)
                .controllerID("hero.android").accessibilityIdentifier("hero.androidUpdate")
        case .upToDate:
            Button {} label: { HeroFitLabel(title: android) }
                .controllerButtonStyle(ConsolePillButtonStyle()).disabled(true).launcherTooltip(txt("update.hint.upToDate") + " · " + android, placement: .above).accessibilityLabel(txt("update.hint.upToDate") + " · " + android)
                .controllerID("hero.android").accessibilityIdentifier("hero.androidUpdate.upToDate")
        case .hidden:
            EmptyView()
        }
    }
}

/// 安卓「更新这款」下的橙色原因（同 HeroUpdateLines 的原因行）：android.update 有几样写几行，不认识的码不写
struct HeroAndroidUpdateLines: View {
    @ObservedObject var model: S2ArmLauncherModel
    @EnvironmentObject var loc: Localizer
    let game: GameSummary
    private func txt(_ id: String) -> String { BackendText.launcherText(id, language: loc.lang.sharedCode) }

    @ViewBuilder var body: some View {
        if case .update(let codes) = model.androidUpdateButton(game) {
            let keys = codes.compactMap(S2ArmLauncherModel.androidUpdateReasonKey)
            if !keys.isEmpty {
                VStack(alignment: .leading, spacing: 4) {
                    ForEach(keys, id: \.self) { key in
                        Label(LauncherCopy.note(txt(key)), systemImage: "arrow.triangle.2.circlepath")
                            .font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.warning).fixedSize(horizontal: false, vertical: true)
                    }
                }
                .labelStyle(LauncherLabelStyle(iconSize: LauncherTheme.IconSize.small))
                .launcherArtShadow()
                .accessibilityElement(children: .contain).accessibilityIdentifier("android.update.lines." + game.id)
            }
        }
    }
}
