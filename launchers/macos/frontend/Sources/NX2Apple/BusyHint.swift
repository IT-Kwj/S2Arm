// S2Arm（不是上游文件）：因为「有任务在跑」而置灰的按钮，悬停说明在等哪个任务、为什么要等（维护者 11-11：同一时间只跑一个任务是单壳方案的特点，
//   不改；但玩家看不出按钮为什么是灰的）。一条模板：「正在＜作业＞《游戏名》。所有游戏都装在同一个 S2Arm App 里……」，作业名取 s2arm.job.title.<种类>。
// 置灰的按钮自己收不到悬停，所以忙时在它上面盖一层透明的悬停区挂说明（只在忙时盖，不忙时什么都不加、不挡点击）。
import SwiftUI
import NXModel
import S2ArmAppleAdapter
import NXLauncher

extension S2ArmLauncherModel {
    /// 有任务在跑时的说明；不忙为 nil
    func busyHint(_ loc: Localizer) -> String? {
        guard let s = busySession else { return nil }   // 主槽优先，其次一局、手机作业
        let key = "s2arm.job.title." + s.kind.rawValue
        let action = loc.t(key) == key ? loc.t("s2arm.job.running") : loc.t(key)
        let name = s.gameID == nil ? "" : loc.t("s2arm.busy.game").replacingOccurrences(of: "{0}", with: s.name)
        return loc.t("s2arm.busy.hint").replacingOccurrences(of: "{0}", with: action).replacingOccurrences(of: "{1}", with: name)
    }
}

extension S2ArmLauncherModel {
    /// 游戏页这款的按钮为什么灰（0.7.3）：共享文案键 entry.blocked.*，nil = 不灰。按钮的置灰判据就是它（不另写一份），说的一定是真原因。
    ///   基础项（iPhone「更新这款」原判据 mainHolds || phoneHolds）：这款在玩 / 主槽在出这款或做别的事 / 手机槽在推这款；
    ///   queue：排在出包队列里也算；androidCheck：点了安卓按钮、正在现读手机列表也算（安卓两颗按钮原判据）
    func entryBlockKey(_ game: GameSummary, queue: Bool = false, androidCheck: Bool = false) -> String? {
        let id = game.id
        if playHolds(id) { return "entry.blocked.playing" }
        if let job = mainJobs.first(where: { $0.gameID == id }) {
            return Self.packKinds.contains(job.kind) ? "entry.blocked.packing" : "entry.blocked.busy"
        }
        if phoneHolds(id) { return "entry.blocked.phone" }
        if queue, exportQueue.contains(where: { $0.game.id == id }) { return "entry.blocked.queued" }
        if androidCheck, androidUpdating.contains(id) { return "entry.blocked.androidCheck" }
        return nil
    }

    /// 右键「出包」「启动设置」等为什么灰：存放位置没连上 / 找不到游戏文件（原判据 location.state 是 offline / missing），nil = 不灰
    static func locationBlockKey(_ game: GameSummary) -> String? {
        switch game.location.state {
        case "offline": return "entry.blocked.offline"
        case "missing": return "entry.blocked.missing"
        default: return nil
        }
    }
}

/// 游戏卡片右键菜单的一行（0.7.3）：菜单和离屏核对图用同一份（cardMenuRows），菜单里每项灰不灰、灰了写哪句说明只在这里定一次
struct CardMenuRow: Identifiable, Equatable {
    enum Title: Equatable { case mac(String), shared(String), busy }   // Mac 字符串表键 / 共享文案键 / 有作业在跑的那句（busyHint，显示时按界面语言取）
    enum Kind: Equatable { case item(enabled: Bool, danger: Bool), note, divider }
    let id: String
    let kind: Kind
    var title: Title = .shared("")
    var symbol = ""
}

extension S2ArmLauncherModel {
    /// 右键「移动」在这款还没有游戏文件夹时为什么灰（location.state == none：作业层 layout.state 的「还没建」），其余为 nil
    static func noFolderKey(_ game: GameSummary) -> String? { game.location.state == "none" ? "entry.blocked.noFolder" : nil }

    /// 游戏卡片右键菜单（游戏库结构 v3）：开始游戏、出包、启动设置、在访达中显示、移动到其他位置、清除缓存、删除；灰的项下面一行写为什么（右键菜单项收不到悬停）。
    func cardMenuRows(_ game: GameSummary) -> [CardMenuRow] {
        let unreachable = Self.locationBlockKey(game)
        let reachable = unreachable == nil
        var rows: [CardMenuRow] = []
        func item(_ id: String, _ title: CardMenuRow.Title, _ symbol: String, _ enabled: Bool = true, danger: Bool = false) {
            rows.append(CardMenuRow(id: id, kind: .item(enabled: enabled, danger: danger), title: title, symbol: symbol))
        }
        func note(_ id: String, _ title: CardMenuRow.Title) { rows.append(CardMenuRow(id: "note." + id, kind: .note, title: title)) }
        if game.playable && reachable { item("play", .mac("library.play"), "play.fill") }
        item("export", .mac("s2arm.export.action"), "shippingbox", reachable)
        item("launchSettings", .shared("library.menu.launchSettings"), "gearshape", reachable)
        if let unreachable { note("unreachable", .shared(unreachable)) }   // 出包、启动设置（及下面的移动、清除缓存）为什么灰
        rows.append(CardMenuRow(id: "divider.1", kind: .divider))
        item("reveal", .shared("library.menu.reveal"), "folder", !game.location.path.isEmpty)
        let jobHeld = gameJobHeld(game.id)
        item("move", .shared("library.menu.move"), "arrow.right.doc.on.clipboard", reachable && game.location.state != "none" && !jobHeld)   // 这款被占着才灰（出别的款照常搬）
        item("clearCache", .shared("library.menu.clearCache"), "sparkles", reachable && !busy)   // 整库口径（clearCache 注释）
        if reachable, let key = Self.noFolderKey(game) { note("noFolder", .shared(key)) }   // 移动因还没有游戏文件夹而灰
        if reachable, jobHeld || busy, busySession != nil { note("busy", .busy) }   // 移动、清除缓存因有作业在跑而灰：说在等谁（busyHint 同判据：有 busySession 才有句子）
        rows.append(CardMenuRow(id: "divider.2", kind: .divider))
        item("delete", .shared("game.delete"), "trash", danger: true)
        return rows
    }
}

/// 右键菜单的离屏核对图（0.7.3）：系统菜单（NSMenu）只能在弹出时由系统画、离屏画不出来，这里按 cardMenuRows 同一份数据画一个菜单样子的视图，
///   只给单测出图核「哪项灰、说明写在哪一行、写什么」，不进界面
struct CardMenuPreview: View {
    @ObservedObject var model: S2ArmLauncherModel
    let rows: [CardMenuRow]
    @EnvironmentObject var loc: Localizer
    func text(_ t: CardMenuRow.Title) -> String {
        switch t {
        case .mac(let k): return loc.t(k)
        case .shared(let k): return BackendText.launcherText(k, language: loc.lang.sharedCode)
        case .busy: return model.busyHint(loc) ?? ""
        }
    }
    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            ForEach(rows) { row in
                switch row.kind {
                case .item(let enabled, let danger):
                    Label(text(row.title), systemImage: row.symbol).font(.system(size: LauncherTheme.IconSize.small))
                        .foregroundStyle(!enabled ? Color.secondary.opacity(0.55) : danger ? LauncherPalette.danger : Color.primary)
                        .padding(.horizontal, 12).padding(.vertical, 4)
                case .note:
                    Text(text(row.title)).font(.system(size: LauncherTheme.IconSize.small)).foregroundStyle(Color.secondary.opacity(0.55))
                        .fixedSize(horizontal: false, vertical: true).padding(.horizontal, 12).padding(.vertical, 4)
                case .divider:
                    Divider().padding(.vertical, 4)
                }
            }
        }
        .padding(.vertical, 6).frame(width: 300, alignment: .leading)
        .launcherFloatingSurface(radius: LauncherTheme.Radius.control)
    }
}

private struct BlockHintModifier: ViewModifier {
    let hint: String?
    func body(content: Content) -> some View {
        content.overlay {
            if let hint {   // 只在置灰时盖（hint 非空 = 置灰），不挡可点时的点击
                Color.clear.contentShape(Rectangle()).help(hint)
                    .accessibilityElement().accessibilityLabel(hint).accessibilityIdentifier("block.hint")
            }
        }
    }
}

private struct BusyHintModifier: ViewModifier {
    @ObservedObject var model: S2ArmLauncherModel
    let disabled: Bool
    @EnvironmentObject var loc: Localizer
    func body(content: Content) -> some View {
        content.overlay {
            if disabled, let hint = model.busyHint(loc) {   // 忙时仍能点的按钮（如出包排队）不盖，免得挡住点击
                Color.clear.contentShape(Rectangle()).help(hint)
                    .accessibilityElement().accessibilityLabel(hint).accessibilityIdentifier("busy.hint")
            }
        }
    }
}

extension View {
    /// 放在 .disabled(…) 之后：忙时悬停说明在等谁、为什么。disabled = 这个按钮此刻是否被禁用（缺省 = 只要忙就禁用的按钮）
    func busyHint(_ model: S2ArmLauncherModel, disabled: Bool = true) -> some View { modifier(BusyHintModifier(model: model, disabled: disabled)) }
    /// 放在 .disabled(…) 之后：hint = 这颗为什么灰（entryBlockKey 的译文），nil = 不灰、什么都不加
    func blockHint(_ hint: String?) -> some View { modifier(BlockHintModifier(hint: hint)) }
}
